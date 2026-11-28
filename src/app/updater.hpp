#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace searcher {

struct SemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    bool valid = false;

    bool operator==(const SemVer&) const = default;
};

struct UpdateInfo {
    std::string status;  // "available" | "up_to_date" | "unconfigured" | "error"
    std::string currentVersion;
    std::string latestVersion;
    std::string releaseNotes;
    std::string releaseUrl;
    std::string assetName;
    std::string assetUrl;
    std::string sha256Url;
    std::string error;
};

using UpdateProgressCallback =
    std::function<void(const std::string& stage, int percent, const std::string& message)>;

// Parse strict stable SemVer ("X.Y.Z" or "vX.Y.Z"). Rejects prerelease suffixes (e.g. "-beta.1").
SemVer parseSemVer(std::string_view text);

// Returns true iff both versions are valid stable SemVer and candidate > current.
bool isNewerVersion(std::string_view current, std::string_view candidate);

// Returns true iff url is strictly HTTPS on an official GitHub release host.
bool isOfficialReleaseUrl(std::string_view url);

// Parses GitHub /releases/latest JSON into UpdateInfo.
UpdateInfo parseGitHubReleaseJson(std::string_view jsonText, std::string_view currentVersion);

// Parses SHA256SUMS.txt content and returns lowercase 64-char hex digest for targetFileName.
std::optional<std::string> parseSha256Sums(std::string_view content, std::string_view targetFileName);

// Computes lowercase 64-char SHA-256 hex digest of a file using Windows CNG (BCrypt).
std::optional<std::string> computeFileSha256Hex(const std::wstring& filePath);

// Constant-time, case-insensitive comparison of two 64-char hex SHA-256 digests.
bool verifySha256Match(std::string_view expectedHex, std::string_view actualHex);

// Queries GitHub Releases API over HTTPS (WinHTTP) for the latest stable release.
UpdateInfo checkForUpdates(std::string_view githubRepo, std::string_view currentVersion);

// Downloads portable ZIP + SHA256SUMS.txt to %TEMP%, verifies SHA-256, extracts via tar.exe,
// and launches the extracted Searcher.exe --apply-update directly (zero console windows).
bool downloadAndStagePortableUpdate(
    const UpdateInfo& info,
    const std::wstring& targetExePath,
    const UpdateProgressCallback& progress,
    std::string& errorOut);

// Executed by the staged Searcher.exe (--apply-update <pid> <targetDir> <stageDir>):
// waits for parent process exit, backs up Searcher.exe, swaps binaries while preserving
// user data, and relaunches targetDir\Searcher.exe --relaunch --cleanup-update <stageDir>.
bool applyStagedPortableUpdate(
    unsigned long parentPid,
    const std::wstring& targetDir,
    const std::wstring& stageDir);

// Removes the temporary staging folder in the background after the helper exits.
void scheduleUpdateCleanup(const std::wstring& stageDir);

}  // namespace searcher
