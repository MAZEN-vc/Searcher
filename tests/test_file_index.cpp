#include "test_runner.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/binary_cache.hpp"
#include "index/crawler_engine.hpp"
#include "index/dir_watcher.hpp"
#include "index/exclusion_filter.hpp"
#include "index/file_index.hpp"
#include "index/index_manager.hpp"
#include "search/search_engine.hpp"
#include "util/utf8.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>

using namespace searcher;

namespace {

uint64_t currentFileTimeTicks() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) |
           static_cast<uint64_t>(ft.dwLowDateTime);
}

struct WatcherThreadGuard {
    std::thread& t;
    HANDLE& stopEvent;
    ~WatcherThreadGuard() {
        if (stopEvent != nullptr) {
            SetEvent(stopEvent);
        }
        if (t.joinable()) {
            t.join();
        }
        if (stopEvent != nullptr) {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
    }
};

bool waitForWatcherArmed(FileIndex& idx, const std::wstring& watchDir, std::vector<std::wstring>& createdProbes) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
    int probeIdx = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        const std::wstring probeWide = watchDir + L"\\__watcher_probe_" + std::to_wstring(probeIdx++) + L".tmp";
        const std::string probeLower = toLowerUtf8(wideToUtf8(probeWide));
        HANDLE hp = CreateFileW(
            probeWide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hp != INVALID_HANDLE_VALUE) {
            CloseHandle(hp);
            createdProbes.push_back(probeWide);
        }
        for (int poll = 0; poll < 5; ++poll) {
            {
                std::shared_lock lock(idx.mutex);
                if (idx.findByPathLower(probeLower).has_value()) {
                    return true;
                }
            }
            Sleep(20);
        }
    }
    return false;
}

}  // namespace

TEST_CASE("FileIndex hierarchical inserts, O(1) dir paths, and cycle guard") {
    FileIndex idx;
    VolumeInfo volC;
    volC.rootPath = "C:\\";
    volC.mode = VolumeMode::NTFS;
    uint16_t vC = idx.addVolume(std::move(volC));

    VolumeInfo volD;
    volD.rootPath = "D:\\Projects";
    volD.mode = VolumeMode::Crawler;
    uint16_t vD = idx.addVolume(std::move(volD));

    uint32_t usersId = idx.addEntry(UINT32_MAX, vC, "Users", EntryFlags::IsDir, 100);
    uint32_t aliceId = idx.addEntry(usersId, vC, "Alice", EntryFlags::IsDir, 101);
    uint32_t docsId = idx.addEntry(aliceId, vC, "Documents", EntryFlags::IsDir, 102);
    uint32_t reportId = idx.addEntry(
        docsId, vC, "Annual_Report.PDF", EntryFlags::HasMeta, 103, 4096, 133000000000000000ULL);
    uint32_t dotfileId = idx.addEntry(docsId, vC, ".gitignore", EntryFlags::HasMeta, 104, 128, 133000000000000000ULL);
    uint32_t projFileId = idx.addEntry(UINT32_MAX, vD, "README.md", EntryFlags::HasMeta, 200, 512, 133000000000000000ULL);

    EXPECT_EQ(idx.activeCount(), size_t{6});
    EXPECT_EQ(idx.getName(reportId), "Annual_Report.PDF");
    EXPECT_EQ(idx.getLowerName(reportId), "annual_report.pdf");
    EXPECT_EQ(idx.getLowerExt(reportId), "pdf");
    EXPECT_EQ(idx.getLowerExt(dotfileId), "");
    EXPECT_EQ(idx.getLowerExt(docsId), "");

    EXPECT_EQ(idx.getDirFullPath(docsId), R"(C:\Users\Alice\Documents)");
    EXPECT_EQ(idx.getDirLowerPath(docsId), R"(c:\users\alice\documents)");
    EXPECT_EQ(idx.getParentPath(reportId), R"(C:\Users\Alice\Documents)");
    EXPECT_EQ(idx.getFullPath(reportId), R"(C:\Users\Alice\Documents\Annual_Report.PDF)");
    EXPECT_EQ(idx.getFullPath(projFileId), R"(D:\Projects\README.md)");

    auto frnHit = idx.findByFrn(vC, 103);
    ASSERT_TRUE(frnHit.has_value());
    EXPECT_EQ(*frnHit, reportId);

    auto pathHit = idx.findByPathLower(R"(c:\users\alice\documents\annual_report.pdf)");
    ASSERT_TRUE(pathHit.has_value());
    EXPECT_EQ(*pathHit, reportId);

    auto dirPathHit = idx.findByPathLower(R"(c:\users\alice\documents\)");
    ASSERT_TRUE(dirPathHit.has_value());
    EXPECT_EQ(*dirPathHit, docsId);

    // Cycle guard when a directory becomes its own ancestor
    EXPECT_TRUE(idx.renameEntry(usersId, docsId, "Users"));
    // rebuildDirPathCaches and getFullPath must terminate safely without infinite loop
    std::string safePath = idx.getFullPath(reportId);
    EXPECT_FALSE(safePath.empty());
}

TEST_CASE("FileIndex rename, move, metadata update, and tombstone deletion") {
    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = "C:\\";
    uint16_t v = idx.addVolume(std::move(vol));

    uint32_t dirA = idx.addEntry(UINT32_MAX, v, "Alpha", EntryFlags::IsDir, 10);
    uint32_t dirSub = idx.addEntry(dirA, v, "Sub", EntryFlags::IsDir, 11);
    uint32_t dirB = idx.addEntry(UINT32_MAX, v, "Beta", EntryFlags::IsDir, 12);
    uint32_t file1 = idx.addEntry(dirSub, v, "draft.txt", 0, 13);
    uint32_t file2 = idx.addEntry(dirSub, v, "keep.log", 0, 14);

    // Update metadata
    EXPECT_TRUE(idx.updateMetadata(file1, 2048, 133500000000000000ULL,
                                   EntryFlags::IsHidden, EntryFlags::IsHidden));
    EXPECT_TRUE(idx.entries()[file1].hasMeta());
    EXPECT_TRUE(idx.entries()[file1].isHidden());
    EXPECT_EQ(idx.entries()[file1].fileSize, int64_t{2048});

    // Move & rename file1 from C:\Alpha\Sub\draft.txt -> C:\Beta\final.md
    EXPECT_TRUE(idx.renameEntry(file1, dirB, "final.md"));
    EXPECT_EQ(idx.getFullPath(file1), R"(C:\Beta\final.md)");
    EXPECT_EQ(idx.getLowerExt(file1), "md");
    EXPECT_FALSE(idx.findByPathLower(R"(c:\alpha\sub\draft.txt)").has_value());
    ASSERT_TRUE(idx.findByPathLower(R"(c:\beta\final.md)").has_value());

    // Rename dirA -> Omega and verify descendant path cache updates
    EXPECT_TRUE(idx.renameEntry(dirA, UINT32_MAX, "Omega"));
    EXPECT_EQ(idx.getFullPath(file2), R"(C:\Omega\Sub\keep.log)");
    ASSERT_TRUE(idx.findByPathLower(R"(c:\omega\sub\keep.log)").has_value());

    // Tombstone deletion of directory cascades to subtree
    EXPECT_EQ(idx.activeCount(), size_t{5});
    EXPECT_TRUE(idx.markDeleted(dirA));
    EXPECT_TRUE(idx.entries()[dirA].isDeleted());
    EXPECT_TRUE(idx.entries()[dirSub].isDeleted());
    EXPECT_TRUE(idx.entries()[file2].isDeleted());
    EXPECT_FALSE(idx.entries()[file1].isDeleted());
    EXPECT_EQ(idx.activeCount(), size_t{2});
    EXPECT_FALSE(idx.findByFrn(v, 14).has_value());
    EXPECT_FALSE(idx.findByPathLower(R"(c:\omega\sub\keep.log)").has_value());
}

TEST_CASE("ExclusionFilter rules") {
    AppSettings settings = AppSettings::defaults();
    settings.indexedDrives = {"C:"};
    settings.extraFolders = {R"(D:\Work)"};
    settings.excludedPaths = {R"(C:\Windows\Logs)", R"(D:\Work\Private\)"};
    settings.excludeNodeModules = true;
    settings.excludeGitDirs = true;

    ExclusionFilter filter(settings);

    EXPECT_TRUE(filter.isExcludedDirName("node_modules"));
    EXPECT_TRUE(filter.isExcludedDirName(".git"));
    EXPECT_TRUE(filter.isExcludedDirName("$recycle.bin"));
    EXPECT_FALSE(filter.isExcludedDirName("documents"));

    EXPECT_TRUE(filter.isExcludedPath(R"(c:\windows\logs)"));
    EXPECT_TRUE(filter.isExcludedPath(R"(c:\windows\logs\system.evtx)"));
    EXPECT_FALSE(filter.isExcludedPath(R"(c:\windows\logs_backup\a.txt)"));
    EXPECT_TRUE(filter.isExcludedPath(R"(d:\work\private\secret.txt)"));

    EXPECT_TRUE(filter.isVolumeOrExtraRoot(R"(c:\)"));
    EXPECT_TRUE(filter.isVolumeOrExtraRoot(R"(d:\work)"));
    EXPECT_FALSE(filter.isVolumeOrExtraRoot(R"(d:\work\sub)"));

    EXPECT_TRUE(filter.shouldExclude(R"(c:\proj\node_modules)", "node_modules", true));
    EXPECT_FALSE(filter.shouldExclude(R"(c:\proj\node_modules)", "node_modules", false));
}

TEST_CASE("SearchEngine + FrecencyStore ranking, chips, sorting, and cancellation") {
    FileIndex idx;
    VolumeInfo volC;
    volC.rootPath = "C:\\";
    uint16_t vC = idx.addVolume(std::move(volC));
    VolumeInfo volD;
    volD.rootPath = "D:\\";
    uint16_t vD = idx.addVolume(std::move(volD));

    const uint64_t nowTicks = currentFileTimeTicks();

    uint32_t srcDir = idx.addEntry(UINT32_MAX, vC, "src", EntryFlags::IsDir, 1);
    uint32_t docsDir = idx.addEntry(UINT32_MAX, vC, "Docs", EntryFlags::IsDir, 2);
    uint32_t archiveDir = idx.addEntry(UINT32_MAX, vD, "Archive", EntryFlags::IsDir, 3);

    uint32_t engineCpp = idx.addEntry(
        srcDir, vC, "search_engine.cpp", EntryFlags::HasMeta, 4, 15000, nowTicks);
    uint32_t parserCpp = idx.addEntry(
        srcDir, vC, "query_parser.cpp", EntryFlags::HasMeta, 5, 12000, nowTicks - 10000000ULL);
    uint32_t reportA = idx.addEntry(
        docsDir, vC, "report.pdf", EntryFlags::HasMeta, 6, 500000, nowTicks);
    uint32_t reportB = idx.addEntry(
        archiveDir, vD, "report.pdf", EntryFlags::HasMeta, 7, 200000, nowTicks);
    uint32_t logoPng = idx.addEntry(
        docsDir, vC, "logo.png", EntryFlags::HasMeta, 8, 8000, nowTicks);
    uint32_t photoJpg = idx.addEntry(
        archiveDir, vD, "photo.jpg", EntryFlags::HasMeta, 9, 2048000, nowTicks);
    uint32_t hiddenFile = idx.addEntry(
        docsDir, vC, "secret_report.txt", EntryFlags::HasMeta | EntryFlags::IsHidden, 10, 100, nowTicks);
    uint32_t oldReport = idx.addEntry(
        archiveDir, vD, "report_old.txt", EntryFlags::HasMeta, 11, 300, nowTicks);

    (void)parserCpp;
    (void)oldReport;

    FrecencyStore frecency;
    // Boost D:\Archive\report.pdf over C:\Docs\report.pdf
    frecency.recordAccess(R"(D:\Archive\report.pdf)");
    frecency.recordAccess(R"(D:\Archive\report.pdf)");

    SearchEngine engine(idx, frecency);
    AppSettings settings = AppSettings::defaults();
    settings.showHiddenFiles = false;
    settings.showSystemFiles = false;
    settings.foldersFirst = true;
    settings.frecencyEnabled = true;
    engine.updateSettings(settings);

    // 1. Completely empty query returns 0 hits
    {
        SearchRequest req;
        req.requestId = 1;
        auto resp = engine.searchSync(req);
        EXPECT_EQ(resp.hits.size(), size_t{0});
        EXPECT_EQ(resp.totalMatches, size_t{0});
    }

    // 2. Empty query + active chipQuery ("folder:", "drive:d", "ext:png;jpg")
    {
        SearchRequest folderReq;
        folderReq.chipQuery = "folder:";
        auto folderResp = engine.searchSync(folderReq);
        EXPECT_EQ(folderResp.totalMatches, size_t{3});
        for (const auto& h : folderResp.hits) {
            EXPECT_TRUE(h.isDir);
        }

        SearchRequest driveReq;
        driveReq.chipQuery = "drive:d";
        auto driveResp = engine.searchSync(driveReq);
        EXPECT_EQ(driveResp.totalMatches, size_t{4}); // Archive, report.pdf, photo.jpg, report_old.txt

        SearchRequest imgReq;
        imgReq.chipQuery = "ext:png;jpg";
        auto imgResp = engine.searchSync(imgReq);
        EXPECT_EQ(imgResp.totalMatches, size_t{2});
    }

    // 3. Images chip narrowed by user ext:png, and conflicting ext:pdf yields 0
    {
        SearchRequest narrowReq;
        narrowReq.query = "ext:png";
        narrowReq.chipQuery = "ext:png;jpg;webp";
        auto narrowResp = engine.searchSync(narrowReq);
        ASSERT_EQ(narrowResp.totalMatches, size_t{1});
        EXPECT_EQ(narrowResp.hits[0].id, logoPng);

        SearchRequest conflictReq;
        conflictReq.query = "ext:pdf";
        conflictReq.chipQuery = "ext:png;jpg;webp";
        auto conflictResp = engine.searchSync(conflictReq);
        EXPECT_EQ(conflictResp.totalMatches, size_t{0});
    }

    // 4. Frecency ranking: D:\Archive\report.pdf outranks C:\Docs\report.pdf, negation excludes report_old
    {
        SearchRequest req;
        req.query = "report !old";
        auto resp = engine.searchSync(req);
        ASSERT_EQ(resp.hits.size(), size_t{2});
        EXPECT_EQ(resp.hits[0].id, reportB);
        EXPECT_EQ(resp.hits[1].id, reportA);
        EXPECT_GT(resp.hits[0].score, resp.hits[1].score);
    }

    // 5. Hidden files toggle
    {
        SearchRequest req;
        req.query = "secret_report";
        EXPECT_EQ(engine.searchSync(req).totalMatches, size_t{0});

        settings.showHiddenFiles = true;
        engine.updateSettings(settings);
        auto resp = engine.searchSync(req);
        ASSERT_EQ(resp.totalMatches, size_t{1});
        EXPECT_EQ(resp.hits[0].id, hiddenFile);
    }

    // 6. Path query matching + spans bounded to hit.name
    {
        SearchRequest req;
        req.query = R"(src\search_engine)";
        auto resp = engine.searchSync(req);
        ASSERT_EQ(resp.totalMatches, size_t{1});
        EXPECT_EQ(resp.hits[0].id, engineCpp);
        ASSERT_FALSE(resp.hits[0].spans.empty());
        EXPECT_EQ(resp.hits[0].spans[0].start, uint16_t{0});
        EXPECT_EQ(resp.hits[0].spans[0].len, uint16_t{13});
    }

    // 7. Size sorting + limit
    {
        SearchRequest req;
        req.query = "file:";
        req.sortBy = SortField::Size;
        req.sortAsc = false;
        req.limit = 2;
        auto resp = engine.searchSync(req);
        ASSERT_EQ(resp.hits.size(), size_t{2});
        EXPECT_GT(resp.totalMatches, size_t{2});
        EXPECT_EQ(resp.hits[0].id, photoJpg);
        EXPECT_EQ(resp.hits[1].id, reportA);
    }

    // 8. Cancellation check
    {
        std::atomic<uint64_t> cancelGen{99};
        SearchRequest req;
        req.query = "report";
        auto cancelled = engine.searchSync(req, &cancelGen, 1);
        EXPECT_EQ(cancelled.hits.size(), size_t{0});
    }

    // 9. Async search execution
    {
        std::mutex m;
        std::condition_variable cv;
        bool gotResult = false;
        SearchResponse asyncResp;

        SearchRequest req;
        req.requestId = 42;
        req.query = "logo";
        engine.searchAsync(req, [&](SearchResponse resp) {
            std::lock_guard<std::mutex> lk(m);
            asyncResp = std::move(resp);
            gotResult = true;
            cv.notify_one();
        });

        std::unique_lock<std::mutex> lk(m);
        ASSERT_TRUE(cv.wait_for(lk, std::chrono::seconds(5), [&]() { return gotResult; }));
        EXPECT_EQ(asyncResp.requestId, uint64_t{42});
        ASSERT_EQ(asyncResp.hits.size(), size_t{1});
        EXPECT_EQ(asyncResp.hits[0].id, logoPng);
    }

    engine.stop();
}

TEST_CASE("SearchEngine direct-first filtering, multi-word precision, joined compounds, and folder context") {
    FileIndex idx;
    VolumeInfo volD;
    volD.rootPath = "D:\\";
    uint16_t vD = idx.addVolume(std::move(volD));

    uint32_t mediaDir = idx.addEntry(UINT32_MAX, vD, "Media", EntryFlags::IsDir, 1);
    uint32_t archiveDir = idx.addEntry(mediaDir, vD, "Archive", EntryFlags::IsDir, 2);
    uint32_t star1 = idx.addEntry(archiveDir, vD, "Star.Map.1.2024.1080p.mp4", EntryFlags::HasMeta, 3, 1000, 100);
    uint32_t star3 = idx.addEntry(archiveDir, vD, "Star Map 3 2025 Final.mp4", EntryFlags::HasMeta, 4, 1000, 100);
    uint32_t noiseClip = idx.addEntry(UINT32_MAX, vD, "How Restarting the System Improves Map Speed(360P).mp4", EntryFlags::HasMeta, 5, 1000, 100);
    uint32_t envFile = idx.addEntry(UINT32_MAX, vD, "environment_variables.json", EntryFlags::HasMeta, 6, 100, 100);

    uint32_t guideDir = idx.addEntry(UINT32_MAX, vD, "The Guide", EntryFlags::IsDir, 7);
    uint32_t guideEp = idx.addEntry(guideDir, vD, "TheGuideS01E1.mp4", EntryFlags::HasMeta, 8, 1000, 100);

    uint32_t alphaDir = idx.addEntry(UINT32_MAX, vD, "Alpha Series", EntryFlags::IsDir, 9);
    uint32_t alphaS1 = idx.addEntry(alphaDir, vD, "S1", EntryFlags::IsDir, 10);
    uint32_t alphaEp1 = idx.addEntry(alphaS1, vD, "S01E1.mp4", EntryFlags::HasMeta, 11, 1000, 100);

    uint32_t noraDir = idx.addEntry(archiveDir, vD, "nora", EntryFlags::IsDir, 12);
    uint32_t noiseArchive = idx.addEntry(mediaDir, vD, "[Archive].The.North.Area.2019.mp4", EntryFlags::HasMeta, 13, 1000, 100);

    (void)envFile;
    (void)noiseArchive;
    (void)alphaEp1;

    FrecencyStore frecency;
    SearchEngine engine(idx, frecency);
    AppSettings settings = AppSettings::defaults();
    settings.fuzzyEnabled = true;
    engine.updateSettings(settings);

    // 1. "star map" matches Star Map clips and rejects "Restarting ... Map Speed"
    {
        SearchRequest req;
        req.query = "star map";
        auto resp = engine.searchSync(req);
        EXPECT_EQ(resp.totalMatches, size_t{2});
        for (const auto& h : resp.hits) {
            EXPECT_NE(h.id, noiseClip);
        }
    }

    // 2. "starmap" matches Star Map clips directly (no environment / fuzzy noise)
    {
        SearchRequest req;
        req.query = "starmap";
        auto resp = engine.searchSync(req);
        EXPECT_EQ(resp.totalMatches, size_t{2});
        EXPECT_TRUE((resp.hits[0].id == star1 || resp.hits[0].id == star3));
    }

    // 3. Typo fallback still works when 0 direct matches exist ("satrmap")
    {
        SearchRequest req;
        req.query = "satrmap";
        auto resp = engine.searchSync(req);
        EXPECT_GE(resp.totalMatches, size_t{1});
    }

    // 4. "the guide" matches joined filename "TheGuideS01E1.mp4" as well as "The Guide" folder
    {
        SearchRequest req;
        req.query = "the guide";
        auto resp = engine.searchSync(req);
        bool sawFolder = false;
        bool sawEp = false;
        for (const auto& h : resp.hits) {
            if (h.id == guideDir) sawFolder = true;
            if (h.id == guideEp) sawEp = true;
        }
        EXPECT_TRUE(sawFolder);
        EXPECT_TRUE(sawEp);
    }

    // 5. "alpha series" shows Alpha Series folder AND its direct child "S1"
    {
        SearchRequest req;
        req.query = "alpha series";
        auto resp = engine.searchSync(req);
        ASSERT_GE(resp.totalMatches, size_t{2});
        EXPECT_EQ(resp.hits[0].id, alphaDir);
        EXPECT_EQ(resp.hits[1].id, alphaS1);
    }

    // 6. "alpha series s1" finds D:\Alpha Series\S1 via parent path + folder name
    {
        SearchRequest req;
        req.query = "alpha series s1";
        auto resp = engine.searchSync(req);
        ASSERT_EQ(resp.totalMatches, size_t{1});
        EXPECT_EQ(resp.hits[0].id, alphaS1);
    }

    // 7. "nora" finds nora without North.Area fuzzy pollution
    {
        SearchRequest req;
        req.query = "nora";
        auto resp = engine.searchSync(req);
        ASSERT_EQ(resp.totalMatches, size_t{1});
        EXPECT_EQ(resp.hits[0].id, noraDir);
    }

    engine.stop();
}

TEST_CASE("FileIndex::adoptFrom swaps staging index cleanly and bumps epoch") {
    FileIndex live;
    VolumeInfo oldVol;
    oldVol.rootPath = "C:\\";
    uint16_t vOld = live.addVolume(std::move(oldVol));
    live.addEntry(UINT32_MAX, vOld, "stale.txt", EntryFlags::HasMeta, 1, 10, 100);
    const uint64_t epochBefore = live.epoch();
    EXPECT_EQ(live.activeCount(), size_t{1});

    FileIndex staging;
    VolumeInfo newVol;
    newVol.rootPath = "D:\\";
    uint16_t vNew = staging.addVolume(std::move(newVol));
    uint32_t dirId = staging.addEntry(UINT32_MAX, vNew, "Media", EntryFlags::IsDir, 2);
    uint32_t fileId = staging.addEntry(dirId, vNew, "Solar.Atlas.2024.mp4", EntryFlags::HasMeta, 3, 2048, 200);
    staging.rebuildDirPathCaches();

    live.adoptFrom(std::move(staging));

    EXPECT_GT(live.epoch(), epochBefore);
    EXPECT_EQ(live.activeCount(), size_t{2});
    EXPECT_FALSE(live.findByPathLower(R"(c:\stale.txt)").has_value());
    EXPECT_EQ(live.getFullPath(fileId), R"(D:\Media\Solar.Atlas.2024.mp4)");
    auto hit = live.findByPathLower(R"(d:\media\solar.atlas.2024.mp4)");
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(*hit, fileId);
    EXPECT_EQ(staging.activeCount(), size_t{0});
}

TEST_CASE("DirWatcher overlapped wait uses near-zero CPU, tracks live changes, and stops cleanly") {
    wchar_t tempBase[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempBase);
    ASSERT_TRUE(len > 0 && len < MAX_PATH);

    const std::wstring watchDir = std::wstring(tempBase) +
        L"SearcherWatchTest_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring helloWide = watchDir + L"\\hello.txt";
    const std::wstring renamedWide = watchDir + L"\\renamed.txt";

    struct TempCleanup {
        std::wstring h, r, d;
        std::vector<std::wstring> probes;
        ~TempCleanup() {
            for (const auto& p : probes) DeleteFileW(p.c_str());
            DeleteFileW(h.c_str());
            DeleteFileW(r.c_str());
            RemoveDirectoryW(d.c_str());
        }
    } cleanup{helloWide, renamedWide, watchDir, {}};

    DeleteFileW(helloWide.c_str());
    DeleteFileW(renamedWide.c_str());
    RemoveDirectoryW(watchDir.c_str());
    ASSERT_TRUE(CreateDirectoryW(watchDir.c_str(), nullptr) != FALSE);

    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = wideToUtf8(watchDir);
    vol.mode = VolumeMode::Crawler;
    const uint16_t v = idx.addVolume(std::move(vol));

    AppSettings settings = AppSettings::defaults();
    settings.excludedPaths.clear();
    settings.excludedDirNames.clear();
    ExclusionFilter filter(settings);

    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ASSERT_TRUE(stopEvent != nullptr);

    std::atomic<bool> overflowCalled{false};
    std::thread watcher([&]() {
        DirWatcher::watchDirectory(
            idx, v, watchDir, filter, stopEvent, [&]() { overflowCalled.store(true); });
    });
    WatcherThreadGuard watcherGuard{watcher, stopEvent};

    auto waitUntil = [](auto pred) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            Sleep(20);
        }
        return pred();
    };

    ASSERT_TRUE(waitForWatcherArmed(idx, watchDir, cleanup.probes));
    for (const auto& p : cleanup.probes) {
        DeleteFileW(p.c_str());
    }
    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.activeCount() == 0;
    }));

    // Idle wait while overlapped ReadDirectoryChangesW is parked
    auto readWatcherCpu100ns = [&]() -> uint64_t {
        FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
        if (!GetThreadTimes(watcher.native_handle(), &ftCreate, &ftExit, &ftKernel, &ftUser)) {
            return 0;
        }
        return ((static_cast<uint64_t>(ftKernel.dwHighDateTime) << 32) | ftKernel.dwLowDateTime) +
               ((static_cast<uint64_t>(ftUser.dwHighDateTime) << 32) | ftUser.dwLowDateTime);
    };
    const uint64_t cpuBeforeIdle = readWatcherCpu100ns();
    Sleep(150);
    const uint64_t cpuAfterIdle = readWatcherCpu100ns();
    EXPECT_LT(cpuAfterIdle - cpuBeforeIdle, uint64_t{500000}); // < 50ms thread CPU while idle

    // 1. Create hello.txt
    HANDLE hf = CreateFileW(
        helloWide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    ASSERT_TRUE(hf != INVALID_HANDLE_VALUE);
    CloseHandle(hf);

    const std::string helloLower = toLowerUtf8(wideToUtf8(helloWide));
    const std::string renamedLower = toLowerUtf8(wideToUtf8(renamedWide));

    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.findByPathLower(helloLower).has_value();
    }));

    // 2. Rename hello.txt -> renamed.txt
    ASSERT_TRUE(MoveFileW(helloWide.c_str(), renamedWide.c_str()) != FALSE);
    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.findByPathLower(renamedLower).has_value() &&
               !idx.findByPathLower(helloLower).has_value();
    }));

    // 3. Delete renamed.txt
    ASSERT_TRUE(DeleteFileW(renamedWide.c_str()) != FALSE);
    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return !idx.findByPathLower(renamedLower).has_value();
    }));

    EXPECT_FALSE(overflowCalled.load());

    const auto stopStart = std::chrono::steady_clock::now();
    SetEvent(stopEvent);
    watcher.join();
    const auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - stopStart).count();
    EXPECT_LT(stopMs, 1000);

    CloseHandle(stopEvent);
    stopEvent = nullptr;
}

TEST_CASE("FileIndex incremental directory rename updates hashes and descendants cleanly") {
    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = "C:\\";
    const uint16_t v = idx.addVolume(std::move(vol));

    const uint32_t projDir = idx.addEntry(UINT32_MAX, v, "Projects", EntryFlags::IsDir, 1);
    const uint32_t alphaDir = idx.addEntry(projDir, v, "Alpha", EntryFlags::IsDir, 2);
    const uint32_t subDir = idx.addEntry(alphaDir, v, "Sub", EntryFlags::IsDir, 3);
    const uint32_t deepDir = idx.addEntry(subDir, v, "Deep", EntryFlags::IsDir, 4);
    const uint32_t deepFile = idx.addEntry(deepDir, v, "file.txt", EntryFlags::HasMeta, 5, 128, 100);
    const uint32_t leafDir = idx.addEntry(alphaDir, v, "EmptyLeaf", EntryFlags::IsDir, 6);
    const uint32_t otherDir = idx.addEntry(UINT32_MAX, v, "Other", EntryFlags::IsDir, 7);

    // 1. Leaf directory rename
    EXPECT_TRUE(idx.renameEntry(leafDir, alphaDir, "RenamedLeaf"));
    EXPECT_FALSE(idx.findByPathLower(R"(c:\projects\alpha\emptyleaf)").has_value());
    auto renamedLeafHit = idx.findByPathLower(R"(c:\projects\alpha\renamedleaf)");
    ASSERT_TRUE(renamedLeafHit.has_value());
    EXPECT_EQ(*renamedLeafHit, leafDir);
    EXPECT_EQ(idx.getFullPath(leafDir), R"(C:\Projects\Alpha\RenamedLeaf)");

    // 2. Move & rename subtree root across parents
    EXPECT_TRUE(idx.renameEntry(alphaDir, otherDir, "Omega"));
    EXPECT_FALSE(idx.findByPathLower(R"(c:\projects\alpha)").has_value());
    EXPECT_FALSE(idx.findByPathLower(R"(c:\projects\alpha\sub)").has_value());
    EXPECT_FALSE(idx.findByPathLower(R"(c:\projects\alpha\sub\deep\file.txt)").has_value());

    ASSERT_TRUE(idx.findByPathLower(R"(c:\other\omega)").has_value());
    ASSERT_TRUE(idx.findByPathLower(R"(c:\other\omega\sub)").has_value());
    ASSERT_TRUE(idx.findByPathLower(R"(c:\other\omega\sub\deep)").has_value());
    auto movedFileHit = idx.findByPathLower(R"(c:\other\omega\sub\deep\file.txt)");
    ASSERT_TRUE(movedFileHit.has_value());
    EXPECT_EQ(*movedFileHit, deepFile);
    EXPECT_EQ(idx.getFullPath(deepFile), R"(C:\Other\Omega\Sub\Deep\file.txt)");
    EXPECT_EQ(idx.getFullPath(leafDir), R"(C:\Other\Omega\RenamedLeaf)");
}

TEST_CASE("SearchEngine 200k-entry latency and path-tier ranking benchmark") {
    FileIndex idx;
    VolumeInfo volC;
    volC.rootPath = "C:\\";
    const uint16_t vC = idx.addVolume(std::move(volC));
    VolumeInfo volD;
    volD.rootPath = "D:\\";
    const uint16_t vD = idx.addVolume(std::move(volD));

    const uint32_t winDir = idx.addEntry(UINT32_MAX, vC, "Windows", EntryFlags::IsDir, 1);
    const uint32_t sys32Dir = idx.addEntry(winDir, vC, "System32", EntryFlags::IsDir, 2);
    const uint32_t usersDir = idx.addEntry(UINT32_MAX, vC, "Users", EntryFlags::IsDir, 3);
    const uint32_t testUserDir = idx.addEntry(usersDir, vC, "Test", EntryFlags::IsDir, 4);
    const uint32_t appDataDir = idx.addEntry(testUserDir, vC, "AppData", EntryFlags::IsDir, 5);
    const uint32_t localDir = idx.addEntry(appDataDir, vC, "Local", EntryFlags::IsDir, 6);
    const uint32_t cacheDir = idx.addEntry(localDir, vC, "Cache", EntryFlags::IsDir, 7);
    const uint32_t pfDir = idx.addEntry(UINT32_MAX, vC, "Program Files", EntryFlags::IsDir, 8);
    const uint32_t appDir = idx.addEntry(pfDir, vC, "App", EntryFlags::IsDir, 9);
    const uint32_t mediaDir = idx.addEntry(UINT32_MAX, vD, "Media", EntryFlags::IsDir, 10);
    const uint32_t releaseDir = idx.addEntry(mediaDir, vD, "Releases", EntryFlags::IsDir, 11);

    const uint32_t cacheAurora =
        idx.addEntry(cacheDir, vC, "aurora_cache.dll", EntryFlags::HasMeta, 12, 4096, 100);
    const uint32_t sysAuro =
        idx.addEntry(sys32Dir, vC, "rdpauroc.dll", EntryFlags::HasMeta, 13, 8192, 100);
    const uint32_t pfItem =
        idx.addEntry(appDir, vC, "helper.dll", EntryFlags::HasMeta, 14, 1024, 100);

    for (uint32_t i = 0; i < 199985; ++i) {
        const uint32_t parent = (i % 3 == 0) ? cacheDir : ((i % 3 == 1) ? sys32Dir : appDir);
        std::string name;
        if (i % 500 == 0) {
            name = "environment_asset_" + std::to_string(i) + ".dat";
        } else if (i % 250 == 0) {
            name = "asset_alpha_" + std::to_string(i) + ".bin";
        } else {
            name = "blob_entry_" + std::to_string(i) + ".tmp";
        }
        idx.addEntry(parent, vC, name, EntryFlags::HasMeta, 100ULL + i, 512, 100);
    }

    const uint32_t userAurora =
        idx.addEntry(releaseDir, vD, "Aurora.Release.2024.1080p.mp4", EntryFlags::HasMeta, 900001, 2000000, 100);
    const uint32_t userStarMap =
        idx.addEntry(releaseDir, vD, "Star Map (2024).mkv", EntryFlags::HasMeta, 900002, 1500000, 100);
    idx.rebuildDirPathCaches();

    EXPECT_EQ(idx.getParentPathTier(cacheAurora), uint8_t{2});
    EXPECT_EQ(idx.getParentPathTier(sysAuro), uint8_t{2});
    EXPECT_EQ(idx.getParentPathTier(pfItem), uint8_t{1});
    EXPECT_EQ(idx.getParentPathTier(userAurora), uint8_t{0});

    FrecencyStore frecency;
    frecency.recordAccess(R"(D:\Media\Releases\Aurora.Release.2024.1080p.mp4)");

    SearchEngine engine(idx, frecency);
    AppSettings settings = AppSettings::defaults();
    settings.fuzzyEnabled = true;
    settings.frecencyEnabled = true;
    engine.updateSettings(settings);

#ifdef NDEBUG
    constexpr double kDirectBudgetMs = 100.0;
    constexpr double kFuzzyBudgetMs = 200.0;
#else
    constexpr double kDirectBudgetMs = 250.0;
    constexpr double kFuzzyBudgetMs = 500.0;
#endif

    // Warm up frecencyCache_ and worker pool before timed blocks
    {
        SearchRequest warmupReq;
        warmupReq.query = "aurora";
        (void)engine.searchSync(warmupReq);
    }

    // 1. Direct query ranks user file ahead of AppData/Windows and meets latency budget
    {
        SearchRequest req;
        req.query = "aurora";
        double bestElapsedMs = std::numeric_limits<double>::max();
        for (int iter = 0; iter < 3; ++iter) {
            const auto resp = engine.searchSync(req);
            ASSERT_GE(resp.hits.size(), size_t{2});
            EXPECT_EQ(resp.hits[0].id, userAurora);
            bestElapsedMs = (std::min)(bestElapsedMs, resp.elapsedMs);
        }
        EXPECT_LT(bestElapsedMs, kDirectBudgetMs);
    }

    // 2. Typo fallback query finds "Star Map (2024).mkv" within budget
    {
        SearchRequest req;
        req.query = "satrmap";
        double bestElapsedMs = std::numeric_limits<double>::max();
        for (int iter = 0; iter < 3; ++iter) {
            const auto resp = engine.searchSync(req);
            ASSERT_GE(resp.hits.size(), size_t{1});
            bool foundStarMap = false;
            for (const auto& h : resp.hits) {
                if (h.id == userStarMap) {
                    foundStarMap = true;
                    break;
                }
            }
            EXPECT_TRUE(foundStarMap);
            bestElapsedMs = (std::min)(bestElapsedMs, resp.elapsedMs);
        }
        EXPECT_LT(bestElapsedMs, kFuzzyBudgetMs);
    }

    // 3. Single-char high-match query with frecency enabled meets latency budget
    {
        SearchRequest req;
        req.query = "a";
        double bestElapsedMs = std::numeric_limits<double>::max();
        for (int iter = 0; iter < 3; ++iter) {
            const auto resp = engine.searchSync(req);
            EXPECT_FALSE(resp.hits.empty());
            bestElapsedMs = (std::min)(bestElapsedMs, resp.elapsedMs);
        }
        EXPECT_LT(bestElapsedMs, kDirectBudgetMs);
    }

    engine.stop();
}

TEST_CASE("FileIndex NameIsLower deduplication, rename transitions, compact, and shrinkToFit") {
    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = "C:\\";
    const uint16_t v = idx.addVolume(std::move(vol));

    const uint32_t dirId = idx.addEntry(UINT32_MAX, v, "docs", EntryFlags::IsDir, 1);
    const uint32_t lowAscii = idx.addEntry(dirId, v, "readme.txt", EntryFlags::HasMeta, 2, 100, 100);
    const uint32_t mixedAscii = idx.addEntry(dirId, v, "Report.PDF", EntryFlags::HasMeta, 3, 200, 100);
    const uint32_t lowUtf8 = idx.addEntry(dirId, v, "caf\xC3\xA9.txt", EntryFlags::HasMeta, 4, 300, 100);
    const uint32_t upperUtf8 = idx.addEntry(dirId, v, "CAF\xC3\x89.TXT", EntryFlags::HasMeta, 5, 400, 100);

    EXPECT_TRUE(idx.entries()[dirId].isNameLower());
    EXPECT_TRUE(idx.entries()[lowAscii].isNameLower());
    EXPECT_FALSE(idx.entries()[mixedAscii].isNameLower());
    EXPECT_TRUE(idx.entries()[lowUtf8].isNameLower());
    EXPECT_FALSE(idx.entries()[upperUtf8].isNameLower());

    EXPECT_EQ(idx.getName(lowAscii), "readme.txt");
    EXPECT_EQ(idx.getLowerName(lowAscii), "readme.txt");
    EXPECT_EQ(idx.getLowerExt(lowAscii), "txt");

    EXPECT_EQ(idx.getName(mixedAscii), "Report.PDF");
    EXPECT_EQ(idx.getLowerName(mixedAscii), "report.pdf");
    EXPECT_EQ(idx.getLowerExt(mixedAscii), "pdf");

    EXPECT_EQ(idx.getLowerName(upperUtf8), "caf\xC3\xA9.txt");
    EXPECT_EQ(idx.getLowerExt(upperUtf8), "txt");

    // Rename lowercase -> mixed-case and mixed-case -> lowercase
    ASSERT_TRUE(idx.renameEntry(lowAscii, dirId, "ReadMe.MD"));
    EXPECT_FALSE(idx.entries()[lowAscii].isNameLower());
    EXPECT_EQ(idx.getName(lowAscii), "ReadMe.MD");
    EXPECT_EQ(idx.getLowerName(lowAscii), "readme.md");
    EXPECT_EQ(idx.getLowerExt(lowAscii), "md");
    EXPECT_FALSE(idx.findByPathLower(R"(c:\docs\readme.txt)").has_value());
    EXPECT_EQ(*idx.findByPathLower(R"(c:\docs\readme.md)"), lowAscii);

    ASSERT_TRUE(idx.renameEntry(mixedAscii, dirId, "report.pdf"));
    EXPECT_TRUE(idx.entries()[mixedAscii].isNameLower());
    EXPECT_EQ(idx.getName(mixedAscii), "report.pdf");
    EXPECT_EQ(idx.getLowerName(mixedAscii), "report.pdf");
    EXPECT_EQ(idx.getLowerExt(mixedAscii), "pdf");

    // Compact & shrinkToFit preserve NameIsLower & lookup tables
    std::vector<uint32_t> temps;
    for (int i = 0; i < 1200; ++i) {
        temps.push_back(idx.addEntry(dirId, v, "tmp_" + std::to_string(i) + ".log", 0, 100ULL + i));
    }
    for (int i = 0; i < 900; ++i) {
        ASSERT_TRUE(idx.markDeleted(temps[static_cast<size_t>(i)]));
    }
    idx.compactIfNeeded(0.25);
    idx.shrinkToFit();

    EXPECT_EQ(idx.activeCount(), size_t{305});
    auto foundLow = idx.findByPathLower(R"(c:\docs\report.pdf)");
    ASSERT_TRUE(foundLow.has_value());
    EXPECT_TRUE(idx.entries()[*foundLow].isNameLower());
    EXPECT_EQ(idx.getLowerExt(*foundLow), "pdf");

    auto foundMixed = idx.findByPathLower(R"(c:\docs\readme.md)");
    ASSERT_TRUE(foundMixed.has_value());
    EXPECT_FALSE(idx.entries()[*foundMixed].isNameLower());
    EXPECT_EQ(idx.getName(*foundMixed), "ReadMe.MD");
}

TEST_CASE("FileIndex directory deletion fast paths and nested subtree cascade") {
    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = "C:\\";
    const uint16_t v = idx.addVolume(std::move(vol));

    const uint32_t emptyDir = idx.addEntry(UINT32_MAX, v, "Empty", EntryFlags::IsDir, 1);
    const uint32_t leafDir = idx.addEntry(UINT32_MAX, v, "Leaf", EntryFlags::IsDir, 2);
    const uint32_t leafFile1 = idx.addEntry(leafDir, v, "a.txt", 0, 3);
    const uint32_t leafFile2 = idx.addEntry(leafDir, v, "b.txt", 0, 4);

    const uint32_t rootDir = idx.addEntry(UINT32_MAX, v, "Tree", EntryFlags::IsDir, 5);
    const uint32_t sub1 = idx.addEntry(rootDir, v, "Sub1", EntryFlags::IsDir, 6);
    const uint32_t sub2 = idx.addEntry(sub1, v, "Sub2", EntryFlags::IsDir, 7);
    const uint32_t deepFile = idx.addEntry(sub2, v, "deep.bin", 0, 8);
    const uint32_t midFile = idx.addEntry(rootDir, v, "mid.txt", 0, 9);

    const uint32_t keepDir = idx.addEntry(UINT32_MAX, v, "Keep", EntryFlags::IsDir, 10);
    const uint32_t keepFile = idx.addEntry(keepDir, v, "stay.txt", 0, 11);

    EXPECT_EQ(idx.activeCount(), size_t{11});

    // Empty dir fast path
    ASSERT_TRUE(idx.markDeleted(emptyDir));
    EXPECT_FALSE(idx.findByPathLower(R"(c:\empty)").has_value());
    EXPECT_FALSE(idx.findByFrn(v, 1).has_value());
    EXPECT_EQ(idx.activeCount(), size_t{10});

    // Leaf dir with files fast path
    ASSERT_TRUE(idx.markDeleted(leafDir));
    EXPECT_TRUE(idx.entries()[leafFile1].isDeleted());
    EXPECT_TRUE(idx.entries()[leafFile2].isDeleted());
    EXPECT_FALSE(idx.findByPathLower(R"(c:\leaf\a.txt)").has_value());
    EXPECT_FALSE(idx.findByFrn(v, 3).has_value());
    EXPECT_EQ(idx.activeCount(), size_t{7});

    // Nested subtree cascade
    ASSERT_TRUE(idx.markDeleted(rootDir));
    EXPECT_TRUE(idx.entries()[rootDir].isDeleted());
    EXPECT_TRUE(idx.entries()[sub1].isDeleted());
    EXPECT_TRUE(idx.entries()[sub2].isDeleted());
    EXPECT_TRUE(idx.entries()[deepFile].isDeleted());
    EXPECT_TRUE(idx.entries()[midFile].isDeleted());
    EXPECT_FALSE(idx.findByPathLower(R"(c:\tree\sub1\sub2\deep.bin)").has_value());
    EXPECT_FALSE(idx.findByFrn(v, 8).has_value());

    // Unrelated entries preserved
    EXPECT_EQ(idx.activeCount(), size_t{2});
    EXPECT_FALSE(idx.entries()[keepDir].isDeleted());
    EXPECT_FALSE(idx.entries()[keepFile].isDeleted());
    EXPECT_EQ(*idx.findByFrn(v, 11), keepFile);
}

TEST_CASE("FileIndex FrnHashTable stress across inserts, deletes, and rehashes") {
    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = "D:\\";
    const uint16_t v = idx.addVolume(std::move(vol));
    const uint32_t dirId = idx.addEntry(UINT32_MAX, v, "Bulk", EntryFlags::IsDir, 1);

    std::vector<uint32_t> ids;
    ids.reserve(5000);
    for (uint32_t i = 0; i < 5000; ++i) {
        ids.push_back(idx.addEntry(dirId, v, "f_" + std::to_string(i) + ".dat", 0, 1000ULL + i));
    }

    for (uint32_t i = 0; i < 5000; ++i) {
        auto hit = idx.findByFrn(v, 1000ULL + i);
        ASSERT_TRUE(hit.has_value());
        EXPECT_EQ(*hit, ids[i]);
    }

    for (uint32_t i = 0; i < 5000; i += 2) {
        ASSERT_TRUE(idx.markDeleted(ids[i]));
    }
    for (uint32_t i = 0; i < 5000; ++i) {
        auto hit = idx.findByFrn(v, 1000ULL + i);
        if (i % 2 == 0) {
            EXPECT_FALSE(hit.has_value());
        } else {
            ASSERT_TRUE(hit.has_value());
            EXPECT_EQ(*hit, ids[i]);
        }
    }

    for (uint32_t i = 0; i < 2000; ++i) {
        const uint32_t newId = idx.addEntry(dirId, v, "n_" + std::to_string(i) + ".dat", 0, 10000ULL + i);
        auto hit = idx.findByFrn(v, 10000ULL + i);
        ASSERT_TRUE(hit.has_value());
        EXPECT_EQ(*hit, newId);
    }
}

TEST_CASE("FileIndex::compactIfNeeded remaps volume rootEntryId") {
    FileIndex idx;
    VolumeInfo vol0;
    vol0.rootPath = "C:\\";
    const uint16_t v0 = idx.addVolume(std::move(vol0));

    VolumeInfo vol1;
    vol1.rootPath = "D:\\Projects";
    const uint16_t v1 = idx.addVolume(std::move(vol1));

    std::vector<uint32_t> dummies;
    dummies.reserve(1200);
    for (int i = 0; i < 1200; ++i) {
        dummies.push_back(idx.addEntry(UINT32_MAX, v0, "dummy_" + std::to_string(i) + ".tmp", 0, 10ULL + i));
    }

    const uint32_t rootDir0 = idx.addEntry(UINT32_MAX, v0, "Root0", EntryFlags::IsDir, 5000);
    const uint32_t rootDir1 = idx.addEntry(UINT32_MAX, v1, "Root1", EntryFlags::IsDir, 6000);
    const uint32_t child1 = idx.addEntry(rootDir1, v1, "main.cpp", EntryFlags::HasMeta, 6001, 256, 1234);

    ASSERT_TRUE(idx.getVolumeMut(v0) != nullptr);
    ASSERT_TRUE(idx.getVolumeMut(v1) != nullptr);
    idx.getVolumeMut(v0)->rootEntryId = rootDir0;
    idx.getVolumeMut(v1)->rootEntryId = rootDir1;

    for (int i = 0; i < 900; ++i) {
        ASSERT_TRUE(idx.markDeleted(dummies[static_cast<size_t>(i)]));
    }
    ASSERT_TRUE(idx.markDeleted(rootDir0));

    idx.compactIfNeeded(0.25);

    EXPECT_EQ(idx.volumes()[v0].rootEntryId, UINT32_MAX);
    const uint32_t remappedRoot1 = idx.volumes()[v1].rootEntryId;
    ASSERT_NE(remappedRoot1, UINT32_MAX);
    ASSERT_LT(remappedRoot1, idx.entries().size());
    EXPECT_EQ(idx.getName(remappedRoot1), "Root1");

    auto childHit = idx.findByPathLower(R"(d:\projects\root1\main.cpp)");
    ASSERT_TRUE(childHit.has_value());
    EXPECT_EQ(idx.entries()[*childHit].parentId, remappedRoot1);
    (void)child1;

    // Out-of-bounds rootEntryId is reset to UINT32_MAX on compaction
    idx.getVolumeMut(v0)->rootEntryId = 999999u;
    auto dummy900 = idx.findByPathLower(R"(c:\dummy_900.tmp)");
    ASSERT_TRUE(dummy900.has_value());
    ASSERT_TRUE(idx.markDeleted(*dummy900));
    idx.compactIfNeeded(0.0);
    EXPECT_EQ(idx.volumes()[v0].rootEntryId, UINT32_MAX);
    EXPECT_EQ(idx.getName(idx.volumes()[v1].rootEntryId), "Root1");
}

TEST_CASE("CrawlerEngine::crawlSubtree deduplicates existing entries and reuses existing dir IDs") {
    wchar_t tempBase[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempBase);
    ASSERT_TRUE(len > 0 && len < MAX_PATH);

    const std::wstring rootDir = std::wstring(tempBase) +
        L"SearcherCrawlDedup_" + std::to_wstring(GetCurrentProcessId());
    const std::wstring subDir = rootDir + L"\\Sub";
    const std::wstring nestedDir = subDir + L"\\Nested";
    const std::wstring existingFile = subDir + L"\\existing.txt";
    const std::wstring newFile = subDir + L"\\new_file.txt";
    const std::wstring nestedExisting = nestedDir + L"\\nested_existing.txt";
    const std::wstring nestedNew = nestedDir + L"\\nested_new.txt";

    struct TempCleanup {
        std::vector<std::wstring> files;
        std::vector<std::wstring> dirs;
        ~TempCleanup() {
            for (const auto& f : files) DeleteFileW(f.c_str());
            for (const auto& d : dirs) RemoveDirectoryW(d.c_str());
        }
    } cleanup{
        { existingFile, newFile, nestedExisting, nestedNew },
        { nestedDir, subDir, rootDir }
    };

    for (const auto& f : cleanup.files) DeleteFileW(f.c_str());
    for (const auto& d : cleanup.dirs) RemoveDirectoryW(d.c_str());

    ASSERT_TRUE(CreateDirectoryW(rootDir.c_str(), nullptr) != FALSE);
    ASSERT_TRUE(CreateDirectoryW(subDir.c_str(), nullptr) != FALSE);
    ASSERT_TRUE(CreateDirectoryW(nestedDir.c_str(), nullptr) != FALSE);

    auto writeTextFile = [](const std::wstring& path, const std::string& body) {
        HANDLE h = CreateFileW(
            path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const BOOL ok = WriteFile(h, body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
        CloseHandle(h);
        return ok != FALSE && written == body.size();
    };

    ASSERT_TRUE(writeTextFile(existingFile, "old"));
    ASSERT_TRUE(writeTextFile(newFile, "fresh_content"));
    ASSERT_TRUE(writeTextFile(nestedExisting, "nest_old"));
    ASSERT_TRUE(writeTextFile(nestedNew, "nest_new"));

    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = wideToUtf8(rootDir);
    vol.mode = VolumeMode::NTFS;
    const uint16_t v = idx.addVolume(std::move(vol));

    const uint32_t subId = idx.addEntry(UINT32_MAX, v, "Sub", EntryFlags::IsDir, 100);
    const uint32_t existingId = idx.addEntry(subId, v, "existing.txt", EntryFlags::HasMeta, 101, 3, 1000);
    const uint32_t nestedId = idx.addEntry(subId, v, "Nested", EntryFlags::IsDir, 102);
    const uint32_t nestedExistingId = idx.addEntry(
        nestedId, v, "nested_existing.txt", EntryFlags::HasMeta, 103, 8, 1000);

    EXPECT_EQ(idx.activeCount(), size_t{4});

    AppSettings settings = AppSettings::defaults();
    settings.excludedPaths.clear();
    settings.excludedDirNames.clear();
    ExclusionFilter filter(settings);

    std::atomic<bool> cancelFlag{false};
    ASSERT_TRUE(CrawlerEngine::crawlSubtree(idx, v, subId, subDir, filter, cancelFlag, nullptr, true));

    // Only new_file.txt and nested_new.txt should have been added (4 + 2 = 6)
    EXPECT_EQ(idx.activeCount(), size_t{6});

    const std::string existingLower = toLowerUtf8(wideToUtf8(existingFile));
    const std::string newLower = toLowerUtf8(wideToUtf8(newFile));
    const std::string nestedExistingLower = toLowerUtf8(wideToUtf8(nestedExisting));
    const std::string nestedNewLower = toLowerUtf8(wideToUtf8(nestedNew));

    auto hitExisting = idx.findByPathLower(existingLower);
    ASSERT_TRUE(hitExisting.has_value());
    EXPECT_EQ(*hitExisting, existingId);

    auto hitNestedExisting = idx.findByPathLower(nestedExistingLower);
    ASSERT_TRUE(hitNestedExisting.has_value());
    EXPECT_EQ(*hitNestedExisting, nestedExistingId);

    auto hitNew = idx.findByPathLower(newLower);
    ASSERT_TRUE(hitNew.has_value());
    EXPECT_EQ(idx.entries()[*hitNew].parentId, subId);
    EXPECT_EQ(idx.entries()[*hitNew].fileSize, int64_t{13});
    EXPECT_TRUE(idx.entries()[*hitNew].hasMeta());

    auto hitNestedNew = idx.findByPathLower(nestedNewLower);
    ASSERT_TRUE(hitNestedNew.has_value());
    EXPECT_EQ(idx.entries()[*hitNestedNew].parentId, nestedId);
    EXPECT_EQ(idx.entries()[*hitNestedNew].fileSize, int64_t{8});
}

TEST_CASE("DirWatcher tracks live modify (size/mtime/attrs) and handles cross-dir moves cleanly") {
    wchar_t tempBase[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempBase);
    ASSERT_TRUE(len > 0 && len < MAX_PATH);

    const std::wstring pidStr = std::to_wstring(GetCurrentProcessId());
    const std::wstring watchDir = std::wstring(tempBase) + L"SearcherWatchMod_" + pidStr;
    const std::wstring outsideDir = std::wstring(tempBase) + L"SearcherWatchOut_" + pidStr;
    const std::wstring gitDir = watchDir + L"\\.git";
    const std::wstring modWide = watchDir + L"\\mod.txt";
    const std::wstring otherWide = watchDir + L"\\other.txt";
    const std::wstring moveSrcWide = watchDir + L"\\move_src.txt";
    const std::wstring gitMovedWide = gitDir + L"\\move_src.txt";
    const std::wstring outsideWide = outsideDir + L"\\mod_out.txt";
    const std::wstring returnedWide = watchDir + L"\\returned.txt";

    struct TempCleanup {
        std::vector<std::wstring> files;
        std::vector<std::wstring> dirs;
        std::vector<std::wstring> probes;
        ~TempCleanup() {
            for (const auto& p : probes) {
                SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(p.c_str());
            }
            for (const auto& f : files) {
                SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(f.c_str());
            }
            for (const auto& d : dirs) {
                SetFileAttributesW(d.c_str(), FILE_ATTRIBUTE_NORMAL);
                RemoveDirectoryW(d.c_str());
            }
        }
    } cleanup{
        { modWide, otherWide, moveSrcWide, gitMovedWide, outsideWide, returnedWide },
        { gitDir, watchDir, outsideDir },
        {}
    };

    for (const auto& f : cleanup.files) {
        SetFileAttributesW(f.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(f.c_str());
    }
    for (const auto& d : cleanup.dirs) {
        RemoveDirectoryW(d.c_str());
    }
    ASSERT_TRUE(CreateDirectoryW(watchDir.c_str(), nullptr) != FALSE);
    ASSERT_TRUE(CreateDirectoryW(outsideDir.c_str(), nullptr) != FALSE);
    ASSERT_TRUE(CreateDirectoryW(gitDir.c_str(), nullptr) != FALSE);

    FileIndex idx;
    VolumeInfo vol;
    vol.rootPath = wideToUtf8(watchDir);
    vol.mode = VolumeMode::Crawler;
    const uint16_t v = idx.addVolume(std::move(vol));

    AppSettings settings = AppSettings::defaults();
    settings.excludedPaths.clear();
    settings.excludedDirNames = { ".git" };
    settings.excludeGitDirs = true;
    ExclusionFilter filter(settings);

    HANDLE stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ASSERT_TRUE(stopEvent != nullptr);

    std::atomic<bool> overflowCalled{false};
    std::thread watcher([&]() {
        DirWatcher::watchDirectory(
            idx, v, watchDir, filter, stopEvent, [&]() { overflowCalled.store(true); });
    });
    WatcherThreadGuard watcherGuard{watcher, stopEvent};

    auto waitUntil = [](auto pred) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            Sleep(20);
        }
        return pred();
    };

    ASSERT_TRUE(waitForWatcherArmed(idx, watchDir, cleanup.probes));
    for (const auto& p : cleanup.probes) {
        DeleteFileW(p.c_str());
    }
    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.activeCount() == 0;
    }));

    auto createEmpty = [](const std::wstring& path) {
        HANDLE h = CreateFileW(
            path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        CloseHandle(h);
        return true;
    };

    ASSERT_TRUE(createEmpty(modWide));
    ASSERT_TRUE(createEmpty(otherWide));
    ASSERT_TRUE(createEmpty(moveSrcWide));

    const std::string modLower = toLowerUtf8(wideToUtf8(modWide));
    const std::string otherLower = toLowerUtf8(wideToUtf8(otherWide));
    const std::string moveSrcLower = toLowerUtf8(wideToUtf8(moveSrcWide));
    const std::string returnedLower = toLowerUtf8(wideToUtf8(returnedWide));

    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.findByPathLower(modLower).has_value() &&
               idx.findByPathLower(otherLower).has_value() &&
               idx.findByPathLower(moveSrcLower).has_value();
    }));

    // 1. Live modify: write 25 bytes to mod.txt and verify size & mtime update
    {
        HANDLE h = CreateFileW(
            modWide.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_TRUE(h != INVALID_HANDLE_VALUE);
        const std::string payload(25, 'X');
        DWORD written = 0;
        ASSERT_TRUE(WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) != FALSE);
        CloseHandle(h);
    }

    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        auto hit = idx.findByPathLower(modLower);
        return hit.has_value() &&
               idx.entries()[*hit].hasMeta() &&
               idx.entries()[*hit].fileSize == int64_t{25} &&
               idx.entries()[*hit].lastWriteTime > 0;
    }));

    // 2. Attribute change: mark mod.txt hidden
    ASSERT_TRUE(SetFileAttributesW(modWide.c_str(), FILE_ATTRIBUTE_HIDDEN) != FALSE);
    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        auto hit = idx.findByPathLower(modLower);
        return hit.has_value() && idx.entries()[*hit].isHidden();
    }));
    SetFileAttributesW(modWide.c_str(), FILE_ATTRIBUTE_NORMAL);

    // 3. Rename into excluded .git, move out of watch dir, modify other.txt, move back in
    ASSERT_TRUE(MoveFileW(moveSrcWide.c_str(), gitMovedWide.c_str()) != FALSE);
    ASSERT_TRUE(MoveFileW(modWide.c_str(), outsideWide.c_str()) != FALSE);
    {
        HANDLE h = CreateFileW(
            otherWide.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_TRUE(h != INVALID_HANDLE_VALUE);
        const std::string payload = "hello";
        DWORD written = 0;
        ASSERT_TRUE(WriteFile(h, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) != FALSE);
        CloseHandle(h);
    }
    ASSERT_TRUE(MoveFileW(outsideWide.c_str(), returnedWide.c_str()) != FALSE);

    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        auto retHit = idx.findByPathLower(returnedLower);
        auto othHit = idx.findByPathLower(otherLower);
        return !idx.findByPathLower(moveSrcLower).has_value() &&
               !idx.findByPathLower(modLower).has_value() &&
               retHit.has_value() && idx.entries()[*retHit].fileSize == int64_t{25} &&
               othHit.has_value() && idx.entries()[*othHit].fileSize == int64_t{5};
    }));

    EXPECT_FALSE(overflowCalled.load());

    SetEvent(stopEvent);
    watcher.join();
    CloseHandle(stopEvent);
    stopEvent = nullptr;
}

TEST_CASE("IndexManager metadata hydration toggle and fast directory-batched hydration") {
    wchar_t tempBase[MAX_PATH]{};
    const DWORD len = GetTempPathW(MAX_PATH, tempBase);
    ASSERT_TRUE(len > 0 && len < MAX_PATH);

    const std::wstring pidStr = std::to_wstring(GetCurrentProcessId());
    const std::wstring rootDir = std::wstring(tempBase) + L"SearcherHydrate_" + pidStr;
    const std::wstring alphaWide = rootDir + L"\\alpha.txt";
    const std::wstring cachePath = std::wstring(tempBase) + L"SearcherHydrateCache_" + pidStr + L".bin";

    struct TempCleanup {
        std::vector<std::wstring> files;
        std::vector<std::wstring> dirs;
        ~TempCleanup() {
            for (const auto& f : files) DeleteFileW(f.c_str());
            for (const auto& d : dirs) RemoveDirectoryW(d.c_str());
        }
    } cleanup{
        { alphaWide, cachePath },
        { rootDir }
    };

    for (const auto& f : cleanup.files) DeleteFileW(f.c_str());
    for (const auto& d : cleanup.dirs) RemoveDirectoryW(d.c_str());
    ASSERT_TRUE(CreateDirectoryW(rootDir.c_str(), nullptr) != FALSE);

    {
        HANDLE h = CreateFileW(
            alphaWide.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        ASSERT_TRUE(h != INVALID_HANDLE_VALUE);
        const std::string data = "12345";
        DWORD written = 0;
        ASSERT_TRUE(WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) != FALSE);
        CloseHandle(h);
    }

    AppSettings settings = AppSettings::defaults();
    settings.indexedDrives.clear();
    settings.extraFolders = { wideToUtf8(rootDir) };
    settings.excludedPaths.clear();
    settings.excludedDirNames.clear();
    settings.lazyMetadataInNtfs = true;
    settings.backgroundMetadataHydration = false;

    FileIndex idx;
    IndexManager mgr(idx, settings, cachePath);

    auto waitUntil = [](auto pred) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(3000);
        while (std::chrono::steady_clock::now() < deadline) {
            if (pred()) return true;
            Sleep(20);
        }
        return pred();
    };

    mgr.start();
    ASSERT_TRUE(waitUntil([&]() { return mgr.status().state == IndexState::Ready; }));

    const std::string alphaLower = toLowerUtf8(wideToUtf8(alphaWide));
    uint32_t unhydAlpha = UINT32_MAX;
    uint32_t ghostId = UINT32_MAX;
    {
        std::unique_lock lock(idx.mutex);
        auto existingAlpha = idx.findByPathLower(alphaLower);
        ASSERT_TRUE(existingAlpha.has_value());
        ASSERT_TRUE(idx.markDeleted(*existingAlpha));

        unhydAlpha = idx.addEntry(UINT32_MAX, 0, "alpha.txt", 0, 0, -1, 0);
        ghostId = idx.addEntry(UINT32_MAX, 0, "missing_ghost.txt", 0, 0, -1, 0);
    }

    // While doHydrate is false, unhydrated entries remain unhydrated
    Sleep(120);
    {
        std::shared_lock lock(idx.mutex);
        EXPECT_FALSE(idx.entries()[unhydAlpha].hasMeta());
        EXPECT_FALSE(idx.entries()[ghostId].hasMeta());
    }

    // Toggle backgroundMetadataHydration ON -> fast directory-batched hydration runs
    settings.backgroundMetadataHydration = true;
    mgr.updateSettings(settings);

    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.entries()[unhydAlpha].hasMeta() &&
               idx.entries()[ghostId].hasMeta() &&
               !mgr.status().metadataHydrating;
    }));

    {
        std::shared_lock lock(idx.mutex);
        EXPECT_EQ(idx.entries()[unhydAlpha].fileSize, int64_t{5});
        EXPECT_GT(idx.entries()[unhydAlpha].lastWriteTime, uint64_t{0});
        EXPECT_EQ(idx.entries()[ghostId].fileSize, int64_t{-1});
        EXPECT_EQ(idx.entries()[ghostId].lastWriteTime, uint64_t{0});
    }
    {
        const IndexStatus st = mgr.status();
        EXPECT_FALSE(st.metadataHydrating);
        EXPECT_GT(st.totalFileItems, size_t{0});
        EXPECT_EQ(st.hydratedItems, st.totalFileItems);
    }

    // Toggle OFF, let watch loop settle, add another unhydrated entry, then toggle ON via !lazyMetadataInNtfs
    settings.backgroundMetadataHydration = false;
    settings.lazyMetadataInNtfs = true;
    mgr.updateSettings(settings);
    Sleep(180);

    uint32_t unhydAlpha2 = UINT32_MAX;
    {
        std::unique_lock lock(idx.mutex);
        ASSERT_TRUE(idx.markDeleted(unhydAlpha));
        unhydAlpha2 = idx.addEntry(UINT32_MAX, 0, "alpha.txt", 0, 0, -1, 0);
    }
    Sleep(120);
    {
        std::shared_lock lock(idx.mutex);
        EXPECT_FALSE(idx.entries()[unhydAlpha2].hasMeta());
    }

    settings.lazyMetadataInNtfs = false;
    mgr.updateSettings(settings);

    ASSERT_TRUE(waitUntil([&]() {
        std::shared_lock lock(idx.mutex);
        return idx.entries()[unhydAlpha2].hasMeta() && !mgr.status().metadataHydrating;
    }));
    {
        std::shared_lock lock(idx.mutex);
        EXPECT_EQ(idx.entries()[unhydAlpha2].fileSize, int64_t{5});
    }

    ASSERT_TRUE(mgr.flushCacheNow());
    FileIndex reloaded;
    ASSERT_TRUE(loadIndexCache(reloaded, settings, cachePath));
    EXPECT_EQ(reloaded.activeCount(), idx.activeCount());

    mgr.stop();
}

TEST_MAIN()
