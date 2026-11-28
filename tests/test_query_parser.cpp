#include "test_runner.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/file_index.hpp"
#include "search/query_parser.hpp"
#include "search/search_engine.hpp"
#include "util/utf8.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

using namespace searcher;

TEST_CASE("QueryParser empty and whitespace queries") {
    EXPECT_TRUE(parseQuery("").isEmpty());
    EXPECT_TRUE(parseQuery("   \t\r\n  ").isEmpty());
    EXPECT_TRUE(parseQuery("! -").isEmpty());

    ParsedQuery folderOnly = parseQuery("folder:");
    EXPECT_FALSE(folderOnly.isEmpty());
    EXPECT_EQ(folderOnly.typeFilter, TypeFilter::Folders);
}

TEST_CASE("QueryParser multi-word, quotes, and path queries") {
    ParsedQuery q = parseQuery(R"(Annual "My File" Report src/search\Engine)");
    ASSERT_EQ(q.terms.size(), size_t{4});

    EXPECT_EQ(q.terms[0].raw, "Annual");
    EXPECT_EQ(q.terms[0].lower, "annual");
    EXPECT_FALSE(q.terms[0].isQuoted);
    EXPECT_FALSE(q.terms[0].hasWildcard);
    EXPECT_FALSE(q.terms[0].isPathQuery);

    EXPECT_EQ(q.terms[1].raw, "My File");
    EXPECT_EQ(q.terms[1].lower, "my file");
    EXPECT_TRUE(q.terms[1].isQuoted);
    EXPECT_FALSE(q.terms[1].hasWildcard);
    EXPECT_FALSE(q.terms[1].isPathQuery);

    EXPECT_EQ(q.terms[2].raw, "Report");
    EXPECT_EQ(q.terms[2].lower, "report");

    EXPECT_EQ(q.terms[3].raw, R"(src/search\Engine)");
    EXPECT_EQ(q.terms[3].lower, R"(src\search\engine)");
    EXPECT_TRUE(q.terms[3].isPathQuery);
}

TEST_CASE("QueryParser negation and wildcards") {
    ParsedQuery q = parseQuery(R"(*.cpp doc? !temp -Backup !"my draft" -"Old Log")");
    ASSERT_EQ(q.terms.size(), size_t{2});
    EXPECT_EQ(q.terms[0].lower, "*.cpp");
    EXPECT_TRUE(q.terms[0].hasWildcard);
    EXPECT_EQ(q.terms[1].lower, "doc?");
    EXPECT_TRUE(q.terms[1].hasWildcard);

    ASSERT_EQ(q.negatedTerms.size(), size_t{4});
    EXPECT_EQ(q.negatedTerms[0], "temp");
    EXPECT_EQ(q.negatedTerms[1], "backup");
    EXPECT_EQ(q.negatedTerms[2], "my draft");
    EXPECT_EQ(q.negatedTerms[3], "old log");
}

TEST_CASE("QueryParser extensions single and multi") {
    ParsedQuery single = parseQuery("ext:.PDF");
    ASSERT_EQ(single.extensions.size(), size_t{1});
    ASSERT_EQ(single.extHashes.size(), size_t{1});
    EXPECT_EQ(single.extensions[0], "pdf");
    EXPECT_EQ(single.extHashes[0], hashExtLower("pdf"));

    ParsedQuery multi = parseQuery("ext:PNG;.jpg;WebP;png");
    ASSERT_EQ(multi.extensions.size(), size_t{3});
    ASSERT_EQ(multi.extHashes.size(), size_t{3});
    EXPECT_EQ(multi.extensions[0], "png");
    EXPECT_EQ(multi.extensions[1], "jpg");
    EXPECT_EQ(multi.extensions[2], "webp");
    EXPECT_EQ(multi.extHashes[0], hashExtLower("png"));
    EXPECT_EQ(multi.extHashes[1], hashExtLower("jpg"));
    EXPECT_EQ(multi.extHashes[2], hashExtLower("webp"));
}

TEST_CASE("QueryParser type, path, and drive filters") {
    EXPECT_EQ(parseQuery("folder:").typeFilter, TypeFilter::Folders);
    EXPECT_EQ(parseQuery("dir:").typeFilter, TypeFilter::Folders);
    EXPECT_EQ(parseQuery("is:folder").typeFilter, TypeFilter::Folders);
    EXPECT_EQ(parseQuery("file:").typeFilter, TypeFilter::Files);
    EXPECT_EQ(parseQuery("is:file").typeFilter, TypeFilter::Files);

    ParsedQuery pathQ = parseQuery(R"(path:"C:\Program Files" path:src/search)");
    ASSERT_EQ(pathQ.pathFilters.size(), size_t{2});
    EXPECT_EQ(pathQ.pathFilters[0], R"(c:\program files)");
    EXPECT_EQ(pathQ.pathFilters[1], R"(src\search)");

    EXPECT_EQ(parseQuery("drive:d").driveFilter, "d");
    EXPECT_EQ(parseQuery("drive:D:").driveFilter, "d");
    EXPECT_EQ(parseQuery("C:").driveFilter, "c");
}

TEST_CASE("QueryParser size filters") {
    ParsedQuery gt = parseQuery("size:>1mb");
    ASSERT_TRUE(gt.minSize.has_value());
    EXPECT_FALSE(gt.maxSize.has_value());
    EXPECT_EQ(*gt.minSize, int64_t{1048577});

    ParsedQuery ge = parseQuery("size:>=1gb");
    ASSERT_TRUE(ge.minSize.has_value());
    EXPECT_EQ(*ge.minSize, int64_t{1073741824});

    ParsedQuery lt = parseQuery("size:<500kb");
    ASSERT_TRUE(lt.maxSize.has_value());
    EXPECT_FALSE(lt.minSize.has_value());
    EXPECT_EQ(*lt.maxSize, int64_t{500LL * 1024LL - 1LL});

    ParsedQuery range = parseQuery("size:1mb..50mb");
    ASSERT_TRUE(range.minSize.has_value());
    ASSERT_TRUE(range.maxSize.has_value());
    EXPECT_EQ(*range.minSize, int64_t{1048576});
    EXPECT_EQ(*range.maxSize, int64_t{50LL * 1024LL * 1024LL});

    ParsedQuery empty = parseQuery("size:empty");
    ASSERT_TRUE(empty.minSize.has_value());
    ASSERT_TRUE(empty.maxSize.has_value());
    EXPECT_EQ(*empty.minSize, int64_t{0});
    EXPECT_EQ(*empty.maxSize, int64_t{0});
}

TEST_CASE("QueryParser date modified filters") {
    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    const uint64_t nowTicks = (static_cast<uint64_t>(nowFt.dwHighDateTime) << 32) |
                              static_cast<uint64_t>(nowFt.dwLowDateTime);
    constexpr uint64_t kDayTicks = 86400ULL * 10000000ULL;

    ParsedQuery today = parseQuery("dm:today");
    ASSERT_TRUE(today.minModified.has_value());
    EXPECT_LE(*today.minModified, nowTicks);
    EXPECT_GT(*today.minModified, nowTicks - 2ULL * kDayTicks);

    ParsedQuery yest = parseQuery("dm:yesterday");
    ASSERT_TRUE(yest.minModified.has_value());
    ASSERT_TRUE(yest.maxModified.has_value());
    EXPECT_LT(*yest.minModified, *yest.maxModified);
    EXPECT_LE(*yest.maxModified, *today.minModified);

    ParsedQuery week = parseQuery("dm:week");
    ASSERT_TRUE(week.minModified.has_value());
    EXPECT_LT(*week.minModified, *today.minModified);

    ParsedQuery month = parseQuery("dm:month");
    ASSERT_TRUE(month.minModified.has_value());
    EXPECT_LT(*month.minModified, *week.minModified);

    ParsedQuery year = parseQuery("dm:year");
    ASSERT_TRUE(year.minModified.has_value());
    EXPECT_LT(*year.minModified, *month.minModified);

    ParsedQuery after = parseQuery("dm:>2025-01-01");
    ASSERT_TRUE(after.minModified.has_value());
    EXPECT_FALSE(after.maxModified.has_value());

    ParsedQuery before = parseQuery("dm:<2025-01-01");
    ASSERT_TRUE(before.maxModified.has_value());
    EXPECT_LT(*before.maxModified, *after.minModified);

    ParsedQuery range = parseQuery("dm:2025-01-01..2025-01-31");
    ASSERT_TRUE(range.minModified.has_value());
    ASSERT_TRUE(range.maxModified.has_value());
    EXPECT_LT(*range.minModified, *range.maxModified);

    ParsedQuery invalid = parseQuery("dm:2025-13-45");
    EXPECT_FALSE(invalid.minModified.has_value());
    EXPECT_FALSE(invalid.maxModified.has_value());
}

TEST_CASE("QueryParser negated directives and preserved literal negations") {
    ParsedQuery negExt = parseQuery("!ext:dll;tmp -ext:.Log,.BAK");
    EXPECT_FALSE(negExt.isEmpty());
    ASSERT_EQ(negExt.excludedExtensions.size(), size_t{4});
    ASSERT_EQ(negExt.excludedExtHashes.size(), size_t{4});
    EXPECT_EQ(negExt.excludedExtensions[0], "dll");
    EXPECT_EQ(negExt.excludedExtensions[1], "tmp");
    EXPECT_EQ(negExt.excludedExtensions[2], "log");
    EXPECT_EQ(negExt.excludedExtensions[3], "bak");
    EXPECT_EQ(negExt.excludedExtHashes[0], hashExtLower("dll"));
    EXPECT_EQ(negExt.excludedExtHashes[2], hashExtLower("log"));

    ParsedQuery exFolders1 = parseQuery("!folder:");
    EXPECT_FALSE(exFolders1.isEmpty());
    EXPECT_TRUE(exFolders1.excludeFolders);
    EXPECT_FALSE(exFolders1.excludeFiles);

    EXPECT_TRUE(parseQuery("-folder:").excludeFolders);
    EXPECT_TRUE(parseQuery("!dir:").excludeFolders);
    EXPECT_TRUE(parseQuery("!is:folder").excludeFolders);
    EXPECT_TRUE(parseQuery("-is:dir").excludeFolders);

    ParsedQuery exFolderTerm = parseQuery("!folder:report");
    EXPECT_FALSE(exFolderTerm.excludeFolders);
    EXPECT_TRUE(exFolderTerm.terms.empty());
    ASSERT_EQ(exFolderTerm.negatedTerms.size(), size_t{1});
    EXPECT_EQ(exFolderTerm.negatedTerms[0], "report");

    ParsedQuery exFiles = parseQuery("!file:");
    EXPECT_FALSE(exFiles.isEmpty());
    EXPECT_TRUE(exFiles.excludeFiles);
    EXPECT_FALSE(exFiles.excludeFolders);
    EXPECT_TRUE(parseQuery("-file:").excludeFiles);
    EXPECT_TRUE(parseQuery("!is:file").excludeFiles);
    EXPECT_TRUE(parseQuery("-is:file").excludeFiles);

    ParsedQuery negPath = parseQuery(R"(!path:windows -path:"Program Files" !path:src/search)");
    EXPECT_FALSE(negPath.isEmpty());
    ASSERT_EQ(negPath.excludedPathFilters.size(), size_t{3});
    EXPECT_EQ(negPath.excludedPathFilters[0], "windows");
    EXPECT_EQ(negPath.excludedPathFilters[1], "program files");
    EXPECT_EQ(negPath.excludedPathFilters[2], R"(src\search)");

    ParsedQuery negDrive = parseQuery("!drive:c -drive:D: !e: !C:");
    EXPECT_FALSE(negDrive.isEmpty());
    ASSERT_EQ(negDrive.excludedDrives.size(), size_t{3});
    EXPECT_EQ(negDrive.excludedDrives[0], "c");
    EXPECT_EQ(negDrive.excludedDrives[1], "d");
    EXPECT_EQ(negDrive.excludedDrives[2], "e");

    ParsedQuery literalNegs =
        parseQuery(R"(!temp -Backup !"my draft" -"Old Log" !c:\windows !unknown:foo !"ext:pdf")");
    EXPECT_TRUE(literalNegs.excludedExtensions.empty());
    EXPECT_TRUE(literalNegs.excludedPathFilters.empty());
    EXPECT_TRUE(literalNegs.excludedDrives.empty());
    EXPECT_FALSE(literalNegs.excludeFolders);
    EXPECT_FALSE(literalNegs.excludeFiles);
    ASSERT_EQ(literalNegs.negatedTerms.size(), size_t{7});
    EXPECT_EQ(literalNegs.negatedTerms[0], "temp");
    EXPECT_EQ(literalNegs.negatedTerms[1], "backup");
    EXPECT_EQ(literalNegs.negatedTerms[2], "my draft");
    EXPECT_EQ(literalNegs.negatedTerms[3], "old log");
    EXPECT_EQ(literalNegs.negatedTerms[4], R"(c:\windows)");
    EXPECT_EQ(literalNegs.negatedTerms[5], "unknown:foo");
    EXPECT_EQ(literalNegs.negatedTerms[6], "ext:pdf");
}

TEST_CASE("QueryParser relative durations, calendar keywords, and partial dates") {
    auto currentUtcTicks = []() -> uint64_t {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) |
               static_cast<uint64_t>(ft.dwLowDateTime);
    };
    constexpr uint64_t kSecTicks = 10000000ULL;
    constexpr uint64_t kHourTicks = 3600ULL * kSecTicks;
    constexpr uint64_t kDayTicks = 86400ULL * kSecTicks;

    const uint64_t tBefore = currentUtcTicks();
    ParsedQuery h24 = parseQuery("dm:24h");
    ParsedQuery d7 = parseQuery("dm:7d");
    ParsedQuery w2 = parseQuery("dm:2w");
    ParsedQuery m3 = parseQuery("dm:3m");
    const uint64_t tAfter = currentUtcTicks();

    ASSERT_TRUE(h24.minModified.has_value());
    EXPECT_FALSE(h24.maxModified.has_value());
    EXPECT_GE(*h24.minModified, tBefore - 24ULL * kHourTicks - 5ULL * kSecTicks);
    EXPECT_LE(*h24.minModified, tAfter - 24ULL * kHourTicks + 5ULL * kSecTicks);

    ASSERT_TRUE(d7.minModified.has_value());
    ASSERT_TRUE(w2.minModified.has_value());
    ASSERT_TRUE(m3.minModified.has_value());
    EXPECT_LT(*m3.minModified, *w2.minModified);
    EXPECT_LT(*w2.minModified, *d7.minModified);
    EXPECT_LT(*d7.minModified, *h24.minModified);
    EXPECT_GE(*m3.minModified, tBefore - 90ULL * kDayTicks - 5ULL * kSecTicks);
    EXPECT_LE(*m3.minModified, tAfter - 90ULL * kDayTicks + 5ULL * kSecTicks);

    ParsedQuery today = parseQuery("dm:today");
    ParsedQuery thisWeek = parseQuery("dm:thisweek");
    ParsedQuery lastWeek = parseQuery("dm:lastweek");
    ParsedQuery thisMonth = parseQuery("dm:thismonth");
    ParsedQuery lastMonth = parseQuery("dm:lastmonth");
    ParsedQuery thisYear = parseQuery("dm:thisyear");

    ASSERT_TRUE(today.minModified.has_value());
    ASSERT_TRUE(thisWeek.minModified.has_value());
    EXPECT_FALSE(thisWeek.maxModified.has_value());
    EXPECT_LE(*thisWeek.minModified, *today.minModified);

    ASSERT_TRUE(lastWeek.minModified.has_value());
    ASSERT_TRUE(lastWeek.maxModified.has_value());
    EXPECT_LT(*lastWeek.minModified, *lastWeek.maxModified);
    EXPECT_LE(*lastWeek.maxModified, *thisWeek.minModified);
    EXPECT_GE(*lastWeek.maxModified - *lastWeek.minModified, 6ULL * kDayTicks);
    EXPECT_LE(*lastWeek.maxModified - *lastWeek.minModified, 8ULL * kDayTicks);

    ASSERT_TRUE(thisMonth.minModified.has_value());
    EXPECT_FALSE(thisMonth.maxModified.has_value());
    EXPECT_LE(*thisMonth.minModified, *today.minModified);

    ASSERT_TRUE(lastMonth.minModified.has_value());
    ASSERT_TRUE(lastMonth.maxModified.has_value());
    EXPECT_LT(*lastMonth.minModified, *lastMonth.maxModified);
    EXPECT_LE(*lastMonth.maxModified, *thisMonth.minModified);

    ASSERT_TRUE(thisYear.minModified.has_value());
    EXPECT_FALSE(thisYear.maxModified.has_value());
    EXPECT_LE(*thisYear.minModified, *thisMonth.minModified);

    // Partial dates: YYYY and YYYY-MM standalone & operators
    ParsedQuery y2025 = parseQuery("dm:2025");
    ParsedQuery y2025Full = parseQuery("dm:2025-01-01..2025-12-31");
    ASSERT_TRUE(y2025.minModified.has_value());
    ASSERT_TRUE(y2025.maxModified.has_value());
    EXPECT_EQ(*y2025.minModified, *y2025Full.minModified);
    EXPECT_EQ(*y2025.maxModified, *y2025Full.maxModified);

    ParsedQuery ym202611 = parseQuery("dm:2026-11");
    ParsedQuery ym202611Full = parseQuery("dm:2026-11-01..2026-11-30");
    ASSERT_TRUE(ym202611.minModified.has_value());
    ASSERT_TRUE(ym202611.maxModified.has_value());
    EXPECT_EQ(*ym202611.minModified, *ym202611Full.minModified);
    EXPECT_EQ(*ym202611.maxModified, *ym202611Full.maxModified);

    ParsedQuery leapFeb = parseQuery("dm:2024-02");
    ParsedQuery leapFebFull = parseQuery("dm:2024-02-01..2024-02-29");
    ASSERT_TRUE(leapFeb.minModified.has_value());
    ASSERT_TRUE(leapFeb.maxModified.has_value());
    EXPECT_EQ(*leapFeb.minModified, *leapFebFull.minModified);
    EXPECT_EQ(*leapFeb.maxModified, *leapFebFull.maxModified);

    ParsedQuery gt2025 = parseQuery("dm:>2025");
    ParsedQuery ge2026 = parseQuery("dm:>=2026-01-01");
    ASSERT_TRUE(gt2025.minModified.has_value());
    EXPECT_FALSE(gt2025.maxModified.has_value());
    EXPECT_EQ(*gt2025.minModified, *ge2026.minModified);

    ParsedQuery lt2025 = parseQuery("dm:<2025");
    ParsedQuery le2024 = parseQuery("dm:<=2024-12-31");
    ASSERT_TRUE(lt2025.maxModified.has_value());
    EXPECT_FALSE(lt2025.minModified.has_value());
    EXPECT_EQ(*lt2025.maxModified, *le2024.maxModified);

    ParsedQuery gtYm = parseQuery("dm:>2026-11");
    ParsedQuery geDec = parseQuery("dm:>=2026-12-01");
    ASSERT_TRUE(gtYm.minModified.has_value());
    EXPECT_EQ(*gtYm.minModified, *geDec.minModified);

    ParsedQuery ltYm = parseQuery("dm:<2026-11");
    ParsedQuery leOct = parseQuery("dm:<=2026-10-31");
    ASSERT_TRUE(ltYm.maxModified.has_value());
    EXPECT_EQ(*ltYm.maxModified, *leOct.maxModified);

    ParsedQuery partialRange = parseQuery("dm:2024..2025");
    ParsedQuery fullRange = parseQuery("dm:2024-01-01..2025-12-31");
    ASSERT_TRUE(partialRange.minModified.has_value());
    ASSERT_TRUE(partialRange.maxModified.has_value());
    EXPECT_EQ(*partialRange.minModified, *fullRange.minModified);
    EXPECT_EQ(*partialRange.maxModified, *fullRange.maxModified);

    ParsedQuery badMonth = parseQuery("dm:2025-13");
    EXPECT_FALSE(badMonth.minModified.has_value());
    EXPECT_FALSE(badMonth.maxModified.has_value());
    ParsedQuery badYear = parseQuery("dm:999");
    EXPECT_FALSE(badYear.minModified.has_value());
    EXPECT_FALSE(badYear.maxModified.has_value());
}

TEST_CASE("SearchEngine negated directives, impossibility, limit==500, and cached frecency") {
    FileIndex idx;
    VolumeInfo volC;
    volC.rootPath = "C:\\";
    const uint16_t vC = idx.addVolume(std::move(volC));
    VolumeInfo volD;
    volD.rootPath = "D:\\";
    const uint16_t vD = idx.addVolume(std::move(volD));

    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    const uint64_t nowTicks = (static_cast<uint64_t>(nowFt.dwHighDateTime) << 32) |
                              static_cast<uint64_t>(nowFt.dwLowDateTime);
    constexpr uint64_t kHourTicks = 3600ULL * 10000000ULL;
    constexpr uint64_t kDayTicks = 86400ULL * 10000000ULL;

    SYSTEMTIME st2025{};
    st2025.wYear = 2025;
    st2025.wMonth = 6;
    st2025.wDay = 15;
    st2025.wHour = 12;
    SYSTEMTIME utc2025{};
    FILETIME ft2025{};
    TzSpecificLocalTimeToSystemTime(nullptr, &st2025, &utc2025);
    SystemTimeToFileTime(&utc2025, &ft2025);
    const uint64_t ticks2025 = (static_cast<uint64_t>(ft2025.dwHighDateTime) << 32) |
                               static_cast<uint64_t>(ft2025.dwLowDateTime);

    const uint32_t winDir = idx.addEntry(UINT32_MAX, vC, "Windows", EntryFlags::IsDir, 1);
    const uint32_t pfDir = idx.addEntry(UINT32_MAX, vC, "Program Files", EntryFlags::IsDir, 2);
    const uint32_t workC = idx.addEntry(UINT32_MAX, vC, "Work", EntryFlags::IsDir, 3);
    const uint32_t workD = idx.addEntry(UINT32_MAX, vD, "Work", EntryFlags::IsDir, 4);

    const uint32_t sysDll =
        idx.addEntry(winDir, vC, "kernel.dll", EntryFlags::HasMeta, 5, 1024, nowTicks - 2ULL * kHourTicks);
    const uint32_t pfExe =
        idx.addEntry(pfDir, vC, "app.exe", EntryFlags::HasMeta, 6, 2048, nowTicks - 3ULL * kDayTicks);
    const uint32_t workTmp =
        idx.addEntry(workC, vC, "scratch.tmp", EntryFlags::HasMeta, 7, 512, ticks2025);
    const uint32_t workExe =
        idx.addEntry(workC, vC, "tool.exe", EntryFlags::HasMeta, 8, 4096, nowTicks - 2ULL * kHourTicks);
    const uint32_t alphaC =
        idx.addEntry(workC, vC, "alpha.txt", EntryFlags::HasMeta, 9, 100, nowTicks - 2ULL * kHourTicks);
    const uint32_t alphaD =
        idx.addEntry(workD, vD, "alpha.txt", EntryFlags::HasMeta, 10, 100, nowTicks - 2ULL * kHourTicks);
    idx.rebuildDirPathCaches();

    FrecencyStore frecency;
    SearchEngine engine(idx, frecency);
    AppSettings settings = AppSettings::defaults();
    settings.frecencyEnabled = true;
    settings.foldersFirst = false;
    engine.updateSettings(settings);

    // 1. !ext:dll;tmp excludes .dll and .tmp files while preserving .exe and .txt
    {
        SearchRequest req;
        req.query = "!ext:dll;tmp !folder:";
        const auto resp = engine.searchSync(req);
        bool sawWorkExe = false;
        for (const auto& h : resp.hits) {
            EXPECT_FALSE(h.isDir);
            EXPECT_NE(h.id, sysDll);
            EXPECT_NE(h.id, workTmp);
            if (h.id == workExe) {
                sawWorkExe = true;
            }
        }
        EXPECT_TRUE(sawWorkExe);
        EXPECT_EQ(resp.totalMatches, size_t{4}); // app.exe, tool.exe, alpha.txt x2
    }

    // 2. !file: returns folders only
    {
        SearchRequest req;
        req.query = "!file:";
        const auto resp = engine.searchSync(req);
        EXPECT_EQ(resp.totalMatches, size_t{4});
        for (const auto& h : resp.hits) {
            EXPECT_TRUE(h.isDir);
        }
    }

    // 3. !path: and !drive:
    {
        SearchRequest req;
        req.query = R"(!path:windows -path:"Program Files" !d: !folder:)";
        const auto resp = engine.searchSync(req);
        EXPECT_EQ(resp.totalMatches, size_t{3}); // scratch.tmp, tool.exe, C:\Work\alpha.txt
        bool sawWorkExe = false;
        for (const auto& h : resp.hits) {
            EXPECT_NE(h.id, sysDll);
            EXPECT_NE(h.id, pfExe);
            EXPECT_NE(h.id, alphaD);
            if (h.id == workExe) {
                sawWorkExe = true;
            }
        }
        EXPECT_TRUE(sawWorkExe);
    }

    // 4. Impossibility and ext intersection with !ext
    {
        SearchRequest r1;
        r1.query = "folder:";
        r1.chipQuery = "!folder:";
        EXPECT_EQ(engine.searchSync(r1).totalMatches, size_t{0});

        SearchRequest r2;
        r2.query = "!folder: !file:";
        EXPECT_EQ(engine.searchSync(r2).totalMatches, size_t{0});

        SearchRequest r3;
        r3.query = "drive:c";
        r3.chipQuery = "!drive:c";
        EXPECT_EQ(engine.searchSync(r3).totalMatches, size_t{0});

        SearchRequest r4;
        r4.query = "ext:dll";
        r4.chipQuery = "!ext:dll";
        EXPECT_EQ(engine.searchSync(r4).totalMatches, size_t{0});

        SearchRequest r5;
        r5.query = "ext:dll;exe !ext:dll";
        const auto resp5 = engine.searchSync(r5);
        EXPECT_EQ(resp5.totalMatches, size_t{2});
        for (const auto& h : resp5.hits) {
            EXPECT_EQ(h.ext, "exe");
        }
    }

    // 5. dm:24h and dm:2025 filtering
    {
        SearchRequest r24;
        r24.query = "dm:24h !folder:";
        const auto resp24 = engine.searchSync(r24);
        EXPECT_EQ(resp24.totalMatches, size_t{4}); // kernel.dll, tool.exe, alpha.txt x2
        bool sawWorkExe = false;
        for (const auto& h : resp24.hits) {
            EXPECT_NE(h.id, pfExe);
            EXPECT_NE(h.id, workTmp);
            if (h.id == workExe) {
                sawWorkExe = true;
            }
        }
        EXPECT_TRUE(sawWorkExe);

        SearchRequest r2025;
        r2025.query = "dm:2025 !folder:";
        const auto resp2025 = engine.searchSync(r2025);
        ASSERT_EQ(resp2025.totalMatches, size_t{1});
        EXPECT_EQ(resp2025.hits[0].id, workTmp);
    }

    // 6. Cached frecency invalidation on recordAccess, clear, and index epoch bump
    {
        frecency.recordAccess(R"(D:\Work\alpha.txt)");
        frecency.recordAccess(R"(D:\Work\alpha.txt)");
        SearchRequest req;
        req.query = "alpha";

        const auto resp1 = engine.searchSync(req);
        ASSERT_EQ(resp1.hits.size(), size_t{2});
        EXPECT_EQ(resp1.hits[0].id, alphaD);
        EXPECT_GT(resp1.hits[0].score, resp1.hits[1].score);

        // Repeat search hits cached snapshot with identical result
        const auto resp2 = engine.searchSync(req);
        ASSERT_EQ(resp2.hits.size(), size_t{2});
        EXPECT_EQ(resp2.hits[0].id, alphaD);
        EXPECT_EQ(resp2.hits[0].score, resp1.hits[0].score);

        // Clearing & re-recording bumps frecency.version() and invalidates cache
        frecency.clear();
        frecency.recordAccess(R"(C:\Work\alpha.txt)");
        frecency.recordAccess(R"(C:\Work\alpha.txt)");
        const auto resp3 = engine.searchSync(req);
        ASSERT_EQ(resp3.hits.size(), size_t{2});
        EXPECT_EQ(resp3.hits[0].id, alphaC);
        EXPECT_GT(resp3.hits[0].score, resp3.hits[1].score);

        // Compacting index remaps IDs & bumps index.epoch(), invalidating cache cleanly
        frecency.clear();
        frecency.recordAccess(R"(D:\Work\alpha.txt)");
        const auto preCompact = engine.searchSync(req);
        ASSERT_EQ(preCompact.hits.size(), size_t{2});
        EXPECT_EQ(preCompact.hits[0].id, alphaD);

        uint32_t currentWorkC = workC;
        {
            std::unique_lock<std::shared_mutex> lock(idx.mutex);
            idx.markDeleted(alphaC);
            std::vector<uint32_t> bulk;
            for (int i = 0; i < 1200; ++i) {
                bulk.push_back(idx.addEntry(workC, vC, "bulk_" + std::to_string(i) + ".dat",
                                            0, 1000ULL + static_cast<uint64_t>(i)));
            }
            for (int i = 0; i < 950; ++i) {
                idx.markDeleted(bulk[static_cast<size_t>(i)]);
            }
            idx.compactIfNeeded(0.25);
            if (auto foundWorkC = idx.findByPathLower(R"(c:\work)"); foundWorkC.has_value()) {
                currentWorkC = *foundWorkC;
            }
            idx.addEntry(currentWorkC, vC, "alpha.txt", EntryFlags::HasMeta, 9999, 100, nowTicks);
        }
        const auto resp4 = engine.searchSync(req);
        ASSERT_EQ(resp4.hits.size(), size_t{2});
        EXPECT_EQ(resp4.hits[0].fullPath, R"(D:\Work\alpha.txt)");
        EXPECT_GT(resp4.hits[0].score, resp4.hits[1].score);
    }

    // 7. SearchRequest::limit default (0 -> cfg.maxResults) vs explicit limit == 500
    {
        {
            std::unique_lock<std::shared_mutex> lock(idx.mutex);
            uint32_t currentWorkC = workC;
            if (auto foundWorkC = idx.findByPathLower(R"(c:\work)"); foundWorkC.has_value()) {
                currentWorkC = *foundWorkC;
            }
            for (int i = 0; i < 505; ++i) {
                idx.addEntry(currentWorkC, vC, "limit_item_" + std::to_string(i) + ".txt",
                             EntryFlags::HasMeta, 5000ULL + static_cast<uint64_t>(i), 64, nowTicks);
            }
        }

        settings.maxResults = 10;
        engine.updateSettings(settings);

        SearchRequest defaultReq;
        defaultReq.query = "limit_item";
        EXPECT_EQ(defaultReq.limit, 0);
        const auto defaultResp = engine.searchSync(defaultReq);
        EXPECT_EQ(defaultResp.totalMatches, size_t{505});
        EXPECT_EQ(defaultResp.hits.size(), size_t{10});

        SearchRequest explicit500Req;
        explicit500Req.query = "limit_item";
        explicit500Req.limit = 500;
        const auto explicit500Resp = engine.searchSync(explicit500Req);
        EXPECT_EQ(explicit500Resp.totalMatches, size_t{505});
        EXPECT_EQ(explicit500Resp.hits.size(), size_t{500});
    }

    engine.stop();
}

TEST_MAIN()
