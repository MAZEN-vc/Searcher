#include "test_runner.hpp"
#include "app/updater.hpp"
#include "config/settings.hpp"
#include "index/binary_cache.hpp"
#include "index/file_index.hpp"
#include "search/query_parser.hpp"
#include "shell/shell_actions.hpp"
#include "shell/startup_manager.hpp"
#include "util/json.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

using namespace searcher;

namespace {

struct TempDirGuard {
    std::filesystem::path dir;

    TempDirGuard() {
        const auto base = std::filesystem::temp_directory_path();
        const DWORD pid = GetCurrentProcessId();
        const ULONGLONG tick = GetTickCount64();
        dir = base / ("searcher_sec_test_" + std::to_string(pid) + "_" + std::to_string(tick));
        std::filesystem::create_directories(dir);
    }

    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

}  // namespace

TEST_CASE("Security: escapePowerShellSingleQuoted doubles ASCII and smart quotes and strips newlines") {
    EXPECT_TRUE(escapePowerShellSingleQuoted(L"C:\\Users\\Alice\\Docs") ==
                L"C:\\Users\\Alice\\Docs");

    EXPECT_TRUE(escapePowerShellSingleQuoted(L"C:\\Users\\O'Brien\\Notes") ==
                L"C:\\Users\\O''Brien\\Notes");

    // Unicode smart single quotes U+2018, U+2019, U+201A, U+201B
    const std::wstring smartInput = L"a\u2018b\u2019c\u201Ad\u201Be";
    const std::wstring smartExpected = L"a\u2018\u2018b\u2019\u2019c\u201A\u201Ad\u201B\u201Be";
    EXPECT_TRUE(escapePowerShellSingleQuoted(smartInput) == smartExpected);

    // Strips CR, LF, and embedded NUL
    std::wstring ctrlInput = L"line1\r\nline2\nline3\r";
    ctrlInput.push_back(L'\0');
    ctrlInput += L"tail'end";
    EXPECT_TRUE(escapePowerShellSingleQuoted(ctrlInput) == L"line1line2line3tail''end");
}

TEST_CASE("Security: isInstalledInProtectedLocation enforces Program Files boundary") {
    EXPECT_TRUE(isInstalledInProtectedLocation(L"C:\\Program Files\\Searcher\\Searcher.exe"));
    EXPECT_TRUE(isInstalledInProtectedLocation(L"c:/program files/Searcher/Searcher.exe"));

    // Sibling prefix spoof must be rejected
    EXPECT_FALSE(isInstalledInProtectedLocation(L"C:\\Program FilesEvil\\Searcher\\Searcher.exe"));
    // User-writable locations must be rejected
    EXPECT_FALSE(isInstalledInProtectedLocation(L"C:\\Users\\alice\\Downloads\\Searcher.exe"));
    // Parent directory traversal escaping Program Files must be rejected
    EXPECT_FALSE(isInstalledInProtectedLocation(L"C:\\Program Files\\..\\Users\\alice\\Searcher.exe"));
}

TEST_CASE("Security: AppSettings validates accentColor and round-trips update fields") {
    std::string err;

    auto validParsed = Json::parse(R"({
        "accentColor": "#0078D4",
        "checkUpdatesOnStartup": false,
        "dismissedUpdateVersion": "1.2.3"
    })", &err);
    ASSERT_TRUE(validParsed.has_value());
    const AppSettings valid = AppSettings::fromJson(*validParsed);
    EXPECT_EQ(valid.accentColor, "#0078D4");
    EXPECT_FALSE(valid.checkUpdatesOnStartup);
    EXPECT_EQ(valid.dismissedUpdateVersion, "1.2.3");

    const AppSettings roundTripped = AppSettings::fromJson(valid.toJson());
    EXPECT_EQ(roundTripped.accentColor, "#0078D4");
    EXPECT_EQ(roundTripped.checkUpdatesOnStartup, false);
    EXPECT_EQ(roundTripped.dismissedUpdateVersion, "1.2.3");

    // Malicious CSS injection in accentColor must fall back to default #0078D4
    auto evilParsed = Json::parse(R"json({
        "accentColor": "red; url(https://evil.example/x)"
    })json", &err);
    ASSERT_TRUE(evilParsed.has_value());
    const AppSettings sanitized = AppSettings::fromJson(*evilParsed);
    EXPECT_EQ(sanitized.accentColor, "#0078D4");

    auto shortHex = Json::parse(R"({ "accentColor": "#FFF" })", &err);
    ASSERT_TRUE(shortHex.has_value());
    EXPECT_EQ(AppSettings::fromJson(*shortHex).accentColor, "#0078D4");

    // Default update settings
    const AppSettings def = AppSettings::defaults();
    EXPECT_TRUE(def.checkUpdatesOnStartup);
    EXPECT_TRUE(def.dismissedUpdateVersion.empty());
}

TEST_CASE("Security: Json::asInt handles extreme and non-finite doubles safely") {
    const Json hugePos(1e30);
    const Json hugeNeg(-1e30);
    const Json nanVal(std::numeric_limits<double>::quiet_NaN());
    const Json infVal(std::numeric_limits<double>::infinity());
    const Json normalDouble(42.7);
    const Json normalNegDouble(-123.0);

    EXPECT_EQ(hugePos.asInt(-7), int64_t{-7});
    EXPECT_EQ(hugeNeg.asInt(-7), int64_t{-7});
    EXPECT_EQ(nanVal.asInt(-7), int64_t{-7});
    EXPECT_EQ(infVal.asInt(-7), int64_t{-7});
    EXPECT_EQ(normalDouble.asInt(-7), int64_t{42});
    EXPECT_EQ(normalNegDouble.asInt(-7), int64_t{-123});
}

TEST_CASE("Security: loadIndexCache rejects crafted V2 NameIsLower cache with extOffset > nameLen") {
    TempDirGuard tmp;
    const std::wstring craftedPath = (tmp.dir / "crafted_v2.bin").wstring();

    AppSettings settings = AppSettings::defaults();
    settings.indexedDrives = {"C:"};

#pragma pack(push, 1)
    struct RawCacheHeader {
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
    struct RawEntry {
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

    const std::string nameArena = "ab.txt1234";  // 10 bytes

    std::vector<uint8_t> payload;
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

    // Crafted entry: NameIsLower set, nameLen=2, lowerLen=10, extOffset=5 (> nameLen, <= lowerLen).
    // Valid FNV-1a checksum so only structural validation can catch it.
    RawEntry bad{};
    bad.id = 0;
    bad.parentId = UINT32_MAX;
    bad.nameOffset = 0;
    bad.nameLen = 2;
    bad.lowerOffset = 0;
    bad.lowerLen = 10;
    bad.extOffset = 5;
    bad.volumeIdx = 0;
    bad.flags = static_cast<uint8_t>(EntryFlags::HasMeta | EntryFlags::NameIsLower);
    bad.reserved = 0;
    bad.extHash = hashExtLower("txt");
    bad.fileRefNum = 101;
    bad.fileSize = 10;
    bad.lastWriteTime = 500;
    appendBytes(payload, &bad, sizeof(bad));
    appendBytes(payload, nameArena.data(), nameArena.size());

    uint64_t checksum = 14695981039346656037ULL;
    for (uint8_t b : payload) {
        checksum ^= b;
        checksum *= 1099511628211ULL;
    }

    RawCacheHeader hdr{};
    std::memcpy(hdr.magic, "SRCH", 4);
    hdr.version = 2;
    hdr.settingsFingerprint = computeIndexSettingsFingerprint(settings);
    hdr.volumeCount = 1;
    hdr.entryCount = 1;
    hdr.activeCount = 1;
    hdr.nameArenaSize = nameArena.size();
    hdr.lowerArenaSize = 0;
    hdr.payloadChecksum = checksum;

    std::vector<uint8_t> fileBytes;
    appendBytes(fileBytes, &hdr, sizeof(hdr));
    appendBytes(fileBytes, payload.data(), payload.size());
    ASSERT_TRUE(writeFileAtomic(craftedPath, fileBytes.data(), fileBytes.size()));

    FileIndex loaded;
    EXPECT_FALSE(loadIndexCache(loaded, settings, craftedPath));
    EXPECT_EQ(loaded.activeCount(), size_t{0});
}

TEST_CASE("QueryParser: !folder:<value> negates term and drive: rejects non-drive words") {
    ParsedQuery negFolder = parseQuery("!folder:cache");
    EXPECT_FALSE(negFolder.excludeFolders);
    EXPECT_TRUE(negFolder.terms.empty());
    ASSERT_EQ(negFolder.negatedTerms.size(), size_t{1});
    EXPECT_EQ(negFolder.negatedTerms[0], "cache");

    ParsedQuery negDir = parseQuery("-dir:Temp");
    EXPECT_FALSE(negDir.excludeFolders);
    EXPECT_TRUE(negDir.terms.empty());
    ASSERT_EQ(negDir.negatedTerms.size(), size_t{1});
    EXPECT_EQ(negDir.negatedTerms[0], "temp");

    ParsedQuery negFile = parseQuery("!file:backup");
    EXPECT_FALSE(negFile.excludeFiles);
    EXPECT_TRUE(negFile.terms.empty());
    ASSERT_EQ(negFile.negatedTerms.size(), size_t{1});
    EXPECT_EQ(negFile.negatedTerms[0], "backup");

    // Empty !folder: still excludes all folders
    ParsedQuery bareNegFolder = parseQuery("!folder:");
    EXPECT_TRUE(bareNegFolder.excludeFolders);
    EXPECT_TRUE(bareNegFolder.negatedTerms.empty());

    // drive: must only accept a single ASCII letter with optional ':'
    EXPECT_TRUE(parseQuery("drive:desktop").driveFilter.empty());
    EXPECT_TRUE(parseQuery("drive:cats").driveFilter.empty());
    EXPECT_TRUE(parseQuery("drive:1").driveFilter.empty());
    EXPECT_EQ(parseQuery("drive:C").driveFilter, "c");
    EXPECT_EQ(parseQuery("drive:c:").driveFilter, "c");
    EXPECT_EQ(parseQuery("drive:D:").driveFilter, "d");
}

TEST_CASE("Updater: parseSemVer and isNewerVersion") {
    const SemVer v100 = parseSemVer("1.0.0");
    EXPECT_TRUE(v100.valid);
    EXPECT_EQ(v100.major, 1);
    EXPECT_EQ(v100.minor, 0);
    EXPECT_EQ(v100.patch, 0);

    const SemVer v120 = parseSemVer("v1.2.0");
    EXPECT_TRUE(v120.valid);
    EXPECT_EQ(v120.major, 1);
    EXPECT_EQ(v120.minor, 2);
    EXPECT_EQ(v120.patch, 0);

    // Prerelease and malformed versions must be rejected
    EXPECT_FALSE(parseSemVer("1.0.0-beta.1").valid);
    EXPECT_FALSE(parseSemVer("v1.2.3-rc1").valid);
    EXPECT_FALSE(parseSemVer("1.2").valid);
    EXPECT_FALSE(parseSemVer("invalid").valid);
    EXPECT_FALSE(parseSemVer("").valid);

    EXPECT_TRUE(isNewerVersion("1.0.0", "1.0.1"));
    EXPECT_TRUE(isNewerVersion("1.0.0", "v1.2.0"));
    EXPECT_TRUE(isNewerVersion("1.9.9", "2.0.0"));
    EXPECT_FALSE(isNewerVersion("1.0.0", "1.0.0"));
    EXPECT_FALSE(isNewerVersion("1.2.0", "1.1.9"));
    EXPECT_FALSE(isNewerVersion("1.0.0", "1.0.1-beta.1"));
    EXPECT_FALSE(isNewerVersion("invalid", "1.0.1"));
    EXPECT_FALSE(isNewerVersion("1.0.0", "invalid"));
}

TEST_CASE("Updater: parseGitHubReleaseJson validates official stable releases and rejects unsafe payloads") {
    // Official URL allowlist checks
    EXPECT_TRUE(isOfficialReleaseUrl(
        "https://github.com/owner/Searcher/releases/download/v1.1.0/Searcher-v1.1.0-win64-portable.zip"));
    EXPECT_TRUE(isOfficialReleaseUrl(
        "https://objects.githubusercontent.com/github-production-release-asset/12345"));
    EXPECT_TRUE(isOfficialReleaseUrl(
        "https://release-assets.githubusercontent.com/github-production-release-asset/12345"));
    EXPECT_FALSE(isOfficialReleaseUrl(
        "http://github.com/owner/Searcher/releases/download/v1.1.0/Searcher-v1.1.0-win64-portable.zip"));
    EXPECT_FALSE(isOfficialReleaseUrl(
        "https://evil.example.com/Searcher-v1.1.0-win64-portable.zip"));

    // 1. Valid stable release
    const std::string validJson = R"({
        "tag_name": "v1.1.0",
        "draft": false,
        "prerelease": false,
        "html_url": "https://github.com/owner/Searcher/releases/tag/v1.1.0",
        "body": "Bug fixes and performance improvements.",
        "assets": [
            {
                "name": "Searcher-v1.1.0-win64-portable.zip",
                "browser_download_url": "https://github.com/owner/Searcher/releases/download/v1.1.0/Searcher-v1.1.0-win64-portable.zip"
            },
            {
                "name": "SHA256SUMS.txt",
                "browser_download_url": "https://github.com/owner/Searcher/releases/download/v1.1.0/SHA256SUMS.txt"
            }
        ]
    })";
    const UpdateInfo ok = parseGitHubReleaseJson(validJson, "1.0.0");
    EXPECT_EQ(ok.status, "available");
    EXPECT_EQ(ok.latestVersion, "1.1.0");
    EXPECT_EQ(ok.assetName, "Searcher-v1.1.0-win64-portable.zip");
    EXPECT_EQ(ok.releaseUrl, "https://github.com/owner/Searcher/releases/tag/v1.1.0");
    EXPECT_FALSE(ok.assetUrl.empty());
    EXPECT_FALSE(ok.sha256Url.empty());

    // Already up to date
    const UpdateInfo same = parseGitHubReleaseJson(validJson, "1.1.0");
    EXPECT_EQ(same.status, "up_to_date");

    // 2. Draft release rejected
    const std::string draftJson = R"({
        "tag_name": "v1.2.0",
        "draft": true,
        "prerelease": false,
        "html_url": "https://github.com/owner/Searcher/releases/tag/v1.2.0",
        "assets": []
    })";
    const UpdateInfo draftInfo = parseGitHubReleaseJson(draftJson, "1.0.0");
    EXPECT_NE(draftInfo.status, "available");

    // 3. Prerelease rejected
    const std::string preJson = R"({
        "tag_name": "v1.2.0",
        "draft": false,
        "prerelease": true,
        "html_url": "https://github.com/owner/Searcher/releases/tag/v1.2.0",
        "assets": []
    })";
    const UpdateInfo preInfo = parseGitHubReleaseJson(preJson, "1.0.0");
    EXPECT_NE(preInfo.status, "available");

    // 4. Plain HTTP asset URL rejected
    const std::string httpAssetJson = R"({
        "tag_name": "v1.1.0",
        "draft": false,
        "prerelease": false,
        "html_url": "https://github.com/owner/Searcher/releases/tag/v1.1.0",
        "assets": [
            {
                "name": "Searcher-v1.1.0-win64-portable.zip",
                "browser_download_url": "http://github.com/owner/Searcher/releases/download/v1.1.0/Searcher-v1.1.0-win64-portable.zip"
            },
            {
                "name": "SHA256SUMS.txt",
                "browser_download_url": "https://github.com/owner/Searcher/releases/download/v1.1.0/SHA256SUMS.txt"
            }
        ]
    })";
    const UpdateInfo httpInfo = parseGitHubReleaseJson(httpAssetJson, "1.0.0");
    EXPECT_EQ(httpInfo.status, "error");

    // 5. Unofficial host asset URL rejected
    const std::string evilHostJson = R"({
        "tag_name": "v1.1.0",
        "draft": false,
        "prerelease": false,
        "html_url": "https://github.com/owner/Searcher/releases/tag/v1.1.0",
        "assets": [
            {
                "name": "Searcher-v1.1.0-win64-portable.zip",
                "browser_download_url": "https://evil.example.com/Searcher-v1.1.0-win64-portable.zip"
            },
            {
                "name": "SHA256SUMS.txt",
                "browser_download_url": "https://github.com/owner/Searcher/releases/download/v1.1.0/SHA256SUMS.txt"
            }
        ]
    })";
    const UpdateInfo evilInfo = parseGitHubReleaseJson(evilHostJson, "1.0.0");
    EXPECT_EQ(evilInfo.status, "error");
}

TEST_CASE("Updater: parseSha256Sums, computeFileSha256Hex, and verifySha256Match") {
    constexpr const char* kAbcSha256 =
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    constexpr const char* kAbcSha256Upper =
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD";
    constexpr const char* kOtherSha256 =
        "0000000000000000000000000000000000000000000000000000000000000000";

    const std::string sumsText =
        "# Searcher release checksums\n"
        "0000000000000000000000000000000000000000000000000000000000000000  Searcher.exe\n"
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD *Searcher-v1.1.0-win64-portable.zip\n";

    const auto parsedZip = parseSha256Sums(sumsText, "Searcher-v1.1.0-win64-portable.zip");
    ASSERT_TRUE(parsedZip.has_value());
    EXPECT_EQ(*parsedZip, kAbcSha256);

    const auto parsedExe = parseSha256Sums(sumsText, "Searcher.exe");
    ASSERT_TRUE(parsedExe.has_value());
    EXPECT_EQ(*parsedExe, kOtherSha256);

    EXPECT_FALSE(parseSha256Sums(sumsText, "missing.zip").has_value());

    TempDirGuard tmp;
    const std::wstring abcPath = (tmp.dir / "abc.bin").wstring();
    ASSERT_TRUE(writeFileAtomic(abcPath, "abc"));

    const auto computed = computeFileSha256Hex(abcPath);
    ASSERT_TRUE(computed.has_value());
    EXPECT_EQ(*computed, kAbcSha256);

    EXPECT_TRUE(verifySha256Match(*parsedZip, *computed));
    EXPECT_TRUE(verifySha256Match(kAbcSha256Upper, *computed));
    EXPECT_FALSE(verifySha256Match(kOtherSha256, *computed));
    EXPECT_FALSE(verifySha256Match("short", *computed));
}

TEST_MAIN()
