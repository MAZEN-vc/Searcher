#include "test_runner.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/binary_cache.hpp"
#include "index/file_index.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace searcher;

namespace {

struct TempDirGuard {
    std::filesystem::path dir;

    TempDirGuard() {
        const auto base = std::filesystem::temp_directory_path();
        const DWORD pid = GetCurrentProcessId();
        const ULONGLONG tick = GetTickCount64();
        dir = base / ("searcher_test_" + std::to_string(pid) + "_" + std::to_string(tick));
        std::filesystem::create_directories(dir);
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

}  // namespace

TEST_CASE("BinaryCache saveIndexCache and loadIndexCache round-trip") {
    TempDirGuard tmp;
    const std::wstring cachePath = (tmp.dir / "index.bin").wstring();

    AppSettings settings = AppSettings::defaults();
    settings.indexedDrives = {"C:", "D:"};
    settings.excludeNodeModules = true;

    FileIndex orig;
    VolumeInfo vC;
    vC.rootPath = "C:\\";
    vC.mode = VolumeMode::NTFS;
    vC.usnJournalId = 0x1122334455667788ULL;
    vC.nextUsn = 987654;
    vC.rootFrn = 5;
    uint16_t volCIdx = orig.addVolume(std::move(vC));

    VolumeInfo vD;
    vD.rootPath = R"(D:\Media)";
    vD.mode = VolumeMode::Crawler;
    uint16_t volDIdx = orig.addVolume(std::move(vD));

    uint32_t docsId = orig.addEntry(UINT32_MAX, volCIdx, "Documents", EntryFlags::IsDir, 100);
    uint32_t pdfId = orig.addEntry(
        docsId, volCIdx, "Caf\xC3\xA9_R\xC3\xA9sum\xC3\xA9.pdf",
        EntryFlags::HasMeta, 101, 65536, 133400000000000000ULL);
    uint32_t deletedId = orig.addEntry(docsId, volCIdx, "stale.tmp", 0, 102);
    EXPECT_TRUE(orig.markDeleted(deletedId));
    uint32_t picId = orig.addEntry(
        UINT32_MAX, volDIdx, "wallpaper.png",
        EntryFlags::HasMeta | EntryFlags::IsHidden, 200, 1048576, 133500000000000000ULL);

    ASSERT_TRUE(saveIndexCache(orig, settings, cachePath));
    EXPECT_TRUE(std::filesystem::exists(cachePath));

    FileIndex loaded;
    ASSERT_TRUE(loadIndexCache(loaded, settings, cachePath));

    EXPECT_EQ(loaded.activeCount(), size_t{3});
    EXPECT_EQ(loaded.entries().size(), size_t{4});
    ASSERT_EQ(loaded.volumes().size(), size_t{2});
    EXPECT_EQ(loaded.volumes()[0].mode, VolumeMode::NTFS);
    EXPECT_EQ(loaded.volumes()[0].usnJournalId, uint64_t{0x1122334455667788ULL});
    EXPECT_EQ(loaded.volumes()[0].nextUsn, int64_t{987654});
    EXPECT_EQ(loaded.volumes()[0].rootFrn, uint64_t{5});
    EXPECT_EQ(loaded.volumes()[1].mode, VolumeMode::Crawler);

    EXPECT_EQ(loaded.getFullPath(pdfId), "C:\\Documents\\Caf\xC3\xA9_R\xC3\xA9sum\xC3\xA9.pdf");
    EXPECT_EQ(loaded.getLowerExt(pdfId), "pdf");
    EXPECT_EQ(loaded.entries()[pdfId].fileSize, int64_t{65536});
    EXPECT_EQ(loaded.entries()[pdfId].lastWriteTime, uint64_t{133400000000000000ULL});
    EXPECT_TRUE(loaded.entries()[deletedId].isDeleted());
    EXPECT_TRUE(loaded.entries()[picId].isHidden());
    EXPECT_EQ(loaded.getFullPath(picId), R"(D:\Media\wallpaper.png)");

    auto frnHit = loaded.findByFrn(volCIdx, 101);
    ASSERT_TRUE(frnHit.has_value());
    EXPECT_EQ(*frnHit, pdfId);
    EXPECT_FALSE(loaded.findByFrn(volCIdx, 102).has_value());

    // Changing indexing settings invalidates cache fingerprint cleanly
    AppSettings changed = settings;
    changed.excludeNodeModules = false;
    FileIndex mismatchIdx;
    EXPECT_FALSE(loadIndexCache(mismatchIdx, changed, cachePath));
}

TEST_CASE("BinaryCache handles missing and corrupt cache gracefully") {
    TempDirGuard tmp;
    AppSettings settings = AppSettings::defaults();
    FileIndex idx;

    // Missing file
    EXPECT_FALSE(loadIndexCache(idx, settings, (tmp.dir / "missing.bin").wstring()));

    // Truncated header
    const std::wstring truncPath = (tmp.dir / "trunc.bin").wstring();
    ASSERT_TRUE(writeFileAtomic(truncPath, "SRCH1234"));
    EXPECT_FALSE(loadIndexCache(idx, settings, truncPath));

    // Save valid cache then corrupt magic & payload checksum
    FileIndex src;
    VolumeInfo v;
    v.rootPath = "C:\\";
    uint16_t vi = src.addVolume(std::move(v));
    (void)src.addEntry(UINT32_MAX, vi, "hello.txt", EntryFlags::HasMeta, 1, 42, 100);

    const std::wstring badMagicPath = (tmp.dir / "bad_magic.bin").wstring();
    ASSERT_TRUE(saveIndexCache(src, settings, badMagicPath));
    auto rawBytesOpt = readFileBytes(badMagicPath);
    ASSERT_TRUE(rawBytesOpt.has_value());
    std::vector<uint8_t> badMagic = *rawBytesOpt;
    badMagic[0] = 'X';
    ASSERT_TRUE(writeFileAtomic(badMagicPath, badMagic.data(), badMagic.size()));
    EXPECT_FALSE(loadIndexCache(idx, settings, badMagicPath));

    const std::wstring badChecksumPath = (tmp.dir / "bad_crc.bin").wstring();
    std::vector<uint8_t> badCrc = *rawBytesOpt;
    ASSERT_GT(badCrc.size(), size_t{64});
    badCrc.back() ^= 0xFF;
    ASSERT_TRUE(writeFileAtomic(badChecksumPath, badCrc.data(), badCrc.size()));
    EXPECT_FALSE(loadIndexCache(idx, settings, badChecksumPath));
}

TEST_CASE("AppSettings JSON and disk round-trip") {
    TempDirGuard tmp;
    const std::wstring settingsPath = (tmp.dir / "settings.json").wstring();

    AppSettings orig = AppSettings::defaults();
    orig.hotkeyModifiers = 0x0002;
    orig.hotkeyVk = 0x4B;
    orig.hotkeyDisplay = "Ctrl+K";
    orig.startMode = "expanded";
    orig.defaultEnterAction = "open";
    orig.defaultDoubleClickAction = "reveal";
    orig.hideAfterAction = false;
    orig.hideOnBlurCompact = false;
    orig.runAtStartup = true;
    orig.autoSuspendWebView = false;
    orig.expandedBounds = WindowBounds{120, 80, 1280, 800, true};

    orig.fuzzyEnabled = false;
    orig.frecencyEnabled = false;
    orig.matchFullPathByDefault = true;
    orig.foldersFirst = false;
    orig.showHiddenFiles = true;
    orig.showSystemFiles = true;
    orig.maxResults = 250;
    orig.hoverActions = HoverActionsConfig{false, true, false, true};

    orig.indexedDrives = {"C:", "E:"};
    orig.extraFolders = {R"(D:\Projects)", R"(D:\Notes)"};
    orig.excludedPaths = {R"(C:\Temp)"};
    orig.excludedDirNames = {"$Recycle.Bin", "Cache"};
    orig.excludeNodeModules = false;
    orig.excludeGitDirs = false;
    orig.lazyMetadataInNtfs = false;
    orig.backgroundMetadataHydration = false;

    orig.theme = "dark";
    orig.accentColor = "#FF6B00";
    orig.backdrop = "solid";
    orig.opacity = 0.85;
    orig.rowDensity = "spacious";
    orig.fontSize = 15;
    orig.showIcons = false;
    orig.showFilterChips = false;
    orig.filterChips.push_back(CustomFilterChip{"rust", "Rust", "code", "ext:rs;toml", true});
    orig.showPinnedAndRecent = false;
    orig.showPreviewPane = false;
    orig.previewMaxBytes = 32768;
    orig.visibleColumns = VisibleColumnsConfig{false, true, false, true};
    orig.columnWidths = ColumnWidthsConfig{340, 110, 180, 130};
    orig.sidebarCollapsed = true;
    orig.previewCollapsed = true;
    orig.showShortcutHints = false;
    orig.pinnedFolders = {PinnedFolder{R"(C:\Users)", "Users"}};
    orig.recentSearches = {"search engine", "ext:cpp"};

    const Json j = orig.toJson();
    AppSettings fromJsonCopy = AppSettings::fromJson(j);
    EXPECT_TRUE(orig == fromJsonCopy);

    ASSERT_TRUE(orig.saveToDisk(settingsPath));
    AppSettings fromDisk = AppSettings::loadFromDisk(settingsPath);
    EXPECT_TRUE(orig == fromDisk);
}

TEST_CASE("FrecencyStore save and load round-trip") {
    TempDirGuard tmp;
    const std::wstring frecencyPath = (tmp.dir / "frecency.json").wstring();

    FrecencyStore store;
    store.recordAccess(R"(C:\Repo\main.cpp)");
    store.recordAccess(R"(C:\Repo\main.cpp)");
    EXPECT_GT(store.getBoost(R"(c:\repo\main.cpp)"), 0);
    ASSERT_TRUE(store.save(frecencyPath));

    FrecencyStore loaded;
    ASSERT_TRUE(loaded.load(frecencyPath));
    EXPECT_EQ(loaded.size(), size_t{1});
    EXPECT_GT(loaded.getBoost(R"(C:\Repo\main.cpp)"), 0);
}

TEST_CASE("BinaryCache v2 streaming round-trip preserves NameIsLower and mixed-case entries") {
    TempDirGuard tmp;
    const std::wstring cachePath = (tmp.dir / "v2.bin").wstring();
    AppSettings settings = AppSettings::defaults();
    settings.indexedDrives = {"C:"};

    FileIndex src;
    VolumeInfo vol;
    vol.rootPath = "C:\\";
    vol.mode = VolumeMode::NTFS;
    vol.usnJournalId = 0xAABBCCDDEEFF0011ULL;
    vol.nextUsn = 4242;
    vol.rootFrn = 5;
    const uint16_t v = src.addVolume(std::move(vol));

    const uint32_t dirId = src.addEntry(UINT32_MAX, v, "projects", EntryFlags::IsDir, 10);
    const uint32_t lowerId = src.addEntry(dirId, v, "cargo.toml", EntryFlags::HasMeta, 11, 256, 133600000000000000ULL);
    const uint32_t mixedId = src.addEntry(dirId, v, "README.MD", EntryFlags::HasMeta, 12, 512, 133600000000000000ULL);
    const uint32_t utf8Id = src.addEntry(dirId, v, "R\xC3\xA9sum\xC3\xA9.PDF", EntryFlags::HasMeta, 13, 1024, 133600000000000000ULL);

    EXPECT_TRUE(src.entries()[lowerId].isNameLower());
    EXPECT_FALSE(src.entries()[mixedId].isNameLower());
    EXPECT_FALSE(src.entries()[utf8Id].isNameLower());

    ASSERT_TRUE(saveIndexCache(src, settings, cachePath));

    FileIndex loaded;
    ASSERT_TRUE(loadIndexCache(loaded, settings, cachePath));
    EXPECT_EQ(loaded.activeCount(), size_t{4});
    EXPECT_TRUE(loaded.entries()[lowerId].isNameLower());
    EXPECT_FALSE(loaded.entries()[mixedId].isNameLower());
    EXPECT_EQ(loaded.getFullPath(lowerId), R"(C:\projects\cargo.toml)");
    EXPECT_EQ(loaded.getLowerName(mixedId), "readme.md");
    EXPECT_EQ(loaded.getLowerExt(mixedId), "md");
    EXPECT_EQ(loaded.getLowerName(utf8Id), "r\xC3\xA9sum\xC3\xA9.pdf");
    EXPECT_EQ(*loaded.findByPathLower(R"(c:\projects\readme.md)"), mixedId);
}

TEST_CASE("BinaryCache loads legacy v1 cache and compacts NameIsLower") {
    TempDirGuard tmp;
    const std::wstring v1Path = (tmp.dir / "legacy_v1.bin").wstring();
    AppSettings settings = AppSettings::defaults();
    settings.indexedDrives = {"C:"};

#pragma pack(push, 1)
    struct V1Header {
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
    struct V1Entry {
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

    auto appendBytes = [](std::vector<uint8_t>& dst, const void* ptr, size_t n) {
        const auto* p = static_cast<const uint8_t*>(ptr);
        dst.insert(dst.end(), p, p + n);
    };
    auto appendStr = [&](std::vector<uint8_t>& dst, std::string_view s) {
        const uint32_t len = static_cast<uint32_t>(s.size());
        appendBytes(dst, &len, sizeof(len));
        appendBytes(dst, s.data(), len);
    };

    const std::string nameArena = "lower.txtMixed.TXT";
    const std::string lowerArena = "lower.txtmixed.txt";

    std::vector<uint8_t> payload;
    // 1 volume
    const uint16_t volIdx = 0;
    const uint8_t modeByte = 1;
    const uint64_t jid = 0;
    const int64_t nextUsn = 0;
    const uint32_t rootEid = UINT32_MAX;
    const uint64_t rootFrn = 0;
    appendBytes(payload, &volIdx, sizeof(volIdx));
    appendBytes(payload, &modeByte, sizeof(modeByte));
    appendBytes(payload, &jid, sizeof(jid));
    appendBytes(payload, &nextUsn, sizeof(nextUsn));
    appendBytes(payload, &rootEid, sizeof(rootEid));
    appendBytes(payload, &rootFrn, sizeof(rootFrn));
    appendStr(payload, "C:\\");
    appendStr(payload, "c:\\");
    appendStr(payload, "C:");

    V1Entry e0{};
    e0.id = 0;
    e0.parentId = UINT32_MAX;
    e0.nameOffset = 0;
    e0.nameLen = 9;
    e0.lowerOffset = 0;
    e0.lowerLen = 9;
    e0.extOffset = 6;
    e0.volumeIdx = 0;
    e0.flags = EntryFlags::HasMeta;
    e0.extHash = hashExtLower("txt");
    e0.fileRefNum = 101;
    e0.fileSize = 10;
    e0.lastWriteTime = 500;
    appendBytes(payload, &e0, sizeof(e0));

    V1Entry e1{};
    e1.id = 1;
    e1.parentId = UINT32_MAX;
    e1.nameOffset = 9;
    e1.nameLen = 9;
    e1.lowerOffset = 9;
    e1.lowerLen = 9;
    e1.extOffset = 6;
    e1.volumeIdx = 0;
    e1.flags = EntryFlags::HasMeta;
    e1.extHash = hashExtLower("txt");
    e1.fileRefNum = 102;
    e1.fileSize = 20;
    e1.lastWriteTime = 600;
    appendBytes(payload, &e1, sizeof(e1));

    appendBytes(payload, nameArena.data(), nameArena.size());
    appendBytes(payload, lowerArena.data(), lowerArena.size());

    uint64_t crc = 14695981039346656037ULL;
    for (uint8_t b : payload) {
        crc ^= b;
        crc *= 1099511628211ULL;
    }

    V1Header hdr{};
    std::memcpy(hdr.magic, "SRCH", 4);
    hdr.version = 1;
    hdr.settingsFingerprint = computeIndexSettingsFingerprint(settings);
    hdr.volumeCount = 1;
    hdr.entryCount = 2;
    hdr.activeCount = 2;
    hdr.nameArenaSize = nameArena.size();
    hdr.lowerArenaSize = lowerArena.size();
    hdr.payloadChecksum = crc;

    std::vector<uint8_t> fileBytes;
    appendBytes(fileBytes, &hdr, sizeof(hdr));
    appendBytes(fileBytes, payload.data(), payload.size());
    ASSERT_TRUE(writeFileAtomic(v1Path, fileBytes.data(), fileBytes.size()));

    FileIndex loaded;
    ASSERT_TRUE(loadIndexCache(loaded, settings, v1Path));
    EXPECT_EQ(loaded.activeCount(), size_t{2});
    EXPECT_TRUE(loaded.entries()[0].isNameLower());
    EXPECT_FALSE(loaded.entries()[1].isNameLower());
    EXPECT_EQ(loaded.getFullPath(0), R"(C:\lower.txt)");
    EXPECT_EQ(loaded.getFullPath(1), R"(C:\Mixed.TXT)");
    EXPECT_EQ(loaded.getLowerName(1), "mixed.txt");
    EXPECT_EQ(loaded.getLowerExt(0), "txt");
    EXPECT_EQ(loaded.getLowerExt(1), "txt");
    EXPECT_EQ(*loaded.findByPathLower(R"(c:\mixed.txt)"), uint32_t{1});
}

TEST_CASE("toLongPath normalizes forward slashes") {
    EXPECT_TRUE(toLongPath(L"").empty());
    EXPECT_EQ(wideToUtf8(toLongPath(L"C:/Users/Alice/file.txt")),
              R"(\\?\C:\Users\Alice\file.txt)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"D:\\Work/Searcher\\src/main.cpp")),
              R"(\\?\D:\Work\Searcher\src\main.cpp)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"C:/")),
              R"(\\?\C:\)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"\\\\server\\share\\sub\\doc.txt")),
              R"(\\?\UNC\server\share\sub\doc.txt)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"//server/share/sub/doc.txt")),
              R"(\\?\UNC\server\share\sub\doc.txt)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"\\\\?\\C:/Already/Prefixed.txt")),
              R"(\\?\C:\Already\Prefixed.txt)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"//?/C:/Slash/Prefixed.txt")),
              R"(\\?\C:\Slash\Prefixed.txt)");
    EXPECT_EQ(wideToUtf8(toLongPath(L"relative/sub/file.txt")),
              R"(relative\sub\file.txt)");
    EXPECT_TRUE(toLongPath(L"C:/Caf\u00E9/r\u00E9sum\u00E9.txt") ==
                L"\\\\?\\C:\\Caf\u00E9\\r\u00E9sum\u00E9.txt");
}

TEST_CASE("writeFileAtomic concurrent multi-threaded stress test") {
    TempDirGuard tmp;
    const std::wstring targetPath = (tmp.dir / "stress_atomic.txt").wstring();

    auto makePayload = [](int threadIdx, int iter) {
        const std::string tag =
            "THREAD=" + std::to_string(threadIdx) + ";ITER=" + std::to_string(iter) + ";";
        std::string out;
        out.reserve(tag.size() * 256);
        for (int k = 0; k < 256; ++k) {
            out += tag;
        }
        return out;
    };

    auto isValidPayload = [](std::string_view text) -> bool {
        if (text.empty()) {
            return false;
        }
        const size_t semi1 = text.find(';');
        if (semi1 == std::string_view::npos) {
            return false;
        }
        const size_t semi2 = text.find(';', semi1 + 1);
        if (semi2 == std::string_view::npos) {
            return false;
        }
        const std::string_view tag = text.substr(0, semi2 + 1);
        if (!tag.starts_with("THREAD=")) {
            return false;
        }
        if (text.size() != tag.size() * 256) {
            return false;
        }
        for (size_t off = 0; off < text.size(); off += tag.size()) {
            if (text.substr(off, tag.size()) != tag) {
                return false;
            }
        }
        return true;
    };

    ASSERT_TRUE(writeFileAtomic(targetPath, makePayload(-1, 0)));

    constexpr int kWriterThreads = 4;
    constexpr int kWritesPerThread = 25;
    std::atomic<int> writeFailures{0};
    std::atomic<int> corruptReads{0};
    std::atomic<bool> stopReader{false};

    std::thread reader([&]() {
        while (!stopReader.load(std::memory_order_acquire)) {
            auto text = readFileText(targetPath);
            if (text.has_value() && !isValidPayload(*text)) {
                corruptReads.fetch_add(1, std::memory_order_relaxed);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    std::vector<std::thread> writers;
    writers.reserve(kWriterThreads);
    for (int t = 0; t < kWriterThreads; ++t) {
        writers.emplace_back([&, t]() {
            for (int iter = 0; iter < kWritesPerThread; ++iter) {
                const std::string payload = makePayload(t, iter);
                if (!writeFileAtomic(targetPath, payload)) {
                    writeFailures.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (auto& w : writers) {
        w.join();
    }
    stopReader.store(true, std::memory_order_release);
    reader.join();

    EXPECT_EQ(writeFailures.load(), 0);
    EXPECT_EQ(corruptReads.load(), 0);

    auto finalText = readFileText(targetPath);
    ASSERT_TRUE(finalText.has_value());
    EXPECT_TRUE(isValidPayload(*finalText));

    size_t fileCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(tmp.dir)) {
        ++fileCount;
        EXPECT_EQ(entry.path().filename().string(), "stress_atomic.txt");
    }
    EXPECT_EQ(fileCount, size_t{1});
}

TEST_CASE("FrecencyStore version tracking and path slash normalization") {
    TempDirGuard tmp;
    const std::wstring frecencyPath = (tmp.dir / "frecency_norm.json").wstring();

    FrecencyStore store;
    EXPECT_EQ(store.version(), uint64_t{0});

    store.recordAccess("");
    EXPECT_EQ(store.version(), uint64_t{0});
    EXPECT_EQ(store.size(), size_t{0});

    store.recordAccess("C:/Repo/Sub/Main.cpp");
    EXPECT_EQ(store.version(), uint64_t{1});
    EXPECT_EQ(store.size(), size_t{1});
    EXPECT_GT(store.getBoost(R"(c:\repo\sub\main.cpp)"), 0);
    EXPECT_GT(store.getBoost("C:/repo/sub/MAIN.CPP"), 0);

    store.recordAccess("C:/Repo/Folder///");
    EXPECT_EQ(store.version(), uint64_t{2});
    EXPECT_EQ(store.size(), size_t{2});
    EXPECT_GT(store.getBoost(R"(C:\Repo\Folder)"), 0);
    EXPECT_GT(store.getBoost(R"(c:\repo\folder\)"), 0);

    store.recordAccess(R"(c:\repo\folder)");
    EXPECT_EQ(store.version(), uint64_t{3});
    EXPECT_EQ(store.size(), size_t{2});

    store.recordAccess("C:/");
    EXPECT_EQ(store.version(), uint64_t{4});
    EXPECT_EQ(store.size(), size_t{3});
    EXPECT_GT(store.getBoost(R"(C:\)"), 0);
    EXPECT_GT(store.getBoost("c:/"), 0);

    bool foundDriveRoot = false;
    for (const auto& [key, boost] : store.snapshotBoosts()) {
        if (key == R"(c:\)") {
            foundDriveRoot = true;
            EXPECT_GT(boost, 0);
        }
    }
    EXPECT_TRUE(foundDriveRoot);

    ASSERT_TRUE(store.save(frecencyPath));
    EXPECT_EQ(store.version(), uint64_t{4});

    FrecencyStore loaded;
    EXPECT_EQ(loaded.version(), uint64_t{0});
    EXPECT_FALSE(loaded.load((tmp.dir / "does_not_exist.json").wstring()));
    EXPECT_EQ(loaded.version(), uint64_t{0});

    const std::wstring rawJsonPath = (tmp.dir / "frecency_raw.json").wstring();
    ASSERT_TRUE(writeFileAtomic(
        rawJsonPath,
        R"({"D:/Logs/App/": {"score": 150.0, "lastAccess": 4102444800, "count": 2}, "D:/": {"score": 120.0, "lastAccess": 4102444800, "count": 1}})"));
    ASSERT_TRUE(loaded.load(rawJsonPath));
    EXPECT_EQ(loaded.version(), uint64_t{1});
    EXPECT_EQ(loaded.size(), size_t{2});
    EXPECT_GT(loaded.getBoost(R"(d:\logs\app)"), 0);
    EXPECT_GT(loaded.getBoost(R"(D:\)"), 0);

    loaded.clear();
    EXPECT_EQ(loaded.size(), size_t{0});
    EXPECT_EQ(loaded.version(), uint64_t{2});
    EXPECT_EQ(loaded.getBoost(R"(d:\logs\app)"), 0);
}

TEST_MAIN()
