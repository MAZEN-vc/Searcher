#include "app/updater.hpp"

#include "util/json.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <winhttp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cwchar>
#include <cwctype>
#include <limits>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace searcher {
namespace {

constexpr size_t kMaxApiResponseBytes = 2u * 1024u * 1024u;
constexpr size_t kMaxSumsFileBytes = 1u * 1024u * 1024u;
constexpr size_t kMaxPackageBytes = 200u * 1024u * 1024u;
constexpr size_t kMaxReleaseNotesChars = 16384u;
constexpr int kMaxRedirects = 5;

std::string_view trimSv(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool startsWithInsensitive(std::string_view text, std::string_view prefix) {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (size_t i = 0; i < prefix.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(text[i]);
        const unsigned char b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

bool endsWithInsensitive(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) {
        return false;
    }
    const size_t offset = text.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(text[offset + i]);
        const unsigned char b = static_cast<unsigned char>(suffix[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

bool equalsInsensitive(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool isSafeAssetName(std::string_view name) {
    if (name.empty() || name.size() > 160) {
        return false;
    }
    if (name.find("..") != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : name) {
        if (c < 0x20u || c == 0x7Fu) {
            return false;
        }
        if (c == '/' || c == '\\' || c == ':' || c == '"' || c == '\'' ||
            c == '<' || c == '>' || c == '|' || c == '&' || c == '^' ||
            c == '%' || c == '!' || c == '*' || c == '?') {
            return false;
        }
    }
    return true;
}

bool isHexChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

char toLowerAscii(char c) {
    if (c >= 'A' && c <= 'Z') {
        return static_cast<char>(c - 'A' + 'a');
    }
    return c;
}

bool isValidGithubRepo(std::string_view repo) {
    if (repo.empty() || repo.find("YOUR_GITHUB_USERNAME") != std::string_view::npos) {
        return false;
    }
    const size_t slash = repo.find('/');
    if (slash == std::string_view::npos || slash == 0 || slash + 1 >= repo.size()) {
        return false;
    }
    if (repo.find('/', slash + 1) != std::string_view::npos) {
        return false;
    }
    for (unsigned char c : repo) {
        if (c == '/') continue;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) {
            return false;
        }
    }
    return true;
}

struct WinHttpGuard {
    HINTERNET h = nullptr;
    WinHttpGuard() = default;
    explicit WinHttpGuard(HINTERNET handle) : h(handle) {}
    ~WinHttpGuard() {
        if (h != nullptr) {
            WinHttpCloseHandle(h);
        }
    }
    WinHttpGuard(const WinHttpGuard&) = delete;
    WinHttpGuard& operator=(const WinHttpGuard&) = delete;
    operator HINTERNET() const { return h; }
};

struct CrackedUrl {
    std::wstring host;
    std::wstring pathAndQuery;
    INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
    bool isHttps = false;
};

bool crackHttpsUrl(std::string_view urlUtf8, CrackedUrl& out) {
    if (urlUtf8.empty()) {
        return false;
    }
    const std::wstring urlWide = utf8ToWide(urlUtf8);
    if (urlWide.empty()) {
        return false;
    }

    URL_COMPONENTSW comps{};
    comps.dwStructSize = sizeof(comps);
    comps.dwHostNameLength = static_cast<DWORD>(-1);
    comps.dwUrlPathLength = static_cast<DWORD>(-1);
    comps.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(urlWide.c_str(), static_cast<DWORD>(urlWide.size()), 0, &comps)) {
        return false;
    }
    if (comps.nScheme != INTERNET_SCHEME_HTTPS || comps.lpszHostName == nullptr || comps.dwHostNameLength == 0) {
        return false;
    }

    out.isHttps = true;
    out.host.assign(comps.lpszHostName, comps.dwHostNameLength);
    out.port = comps.nPort != 0 ? comps.nPort : INTERNET_DEFAULT_HTTPS_PORT;
    out.pathAndQuery.clear();
    if (comps.lpszUrlPath != nullptr && comps.dwUrlPathLength > 0) {
        out.pathAndQuery.append(comps.lpszUrlPath, comps.dwUrlPathLength);
    } else {
        out.pathAndQuery = L"/";
    }
    if (comps.lpszExtraInfo != nullptr && comps.dwExtraInfoLength > 0) {
        out.pathAndQuery.append(comps.lpszExtraInfo, comps.dwExtraInfoLength);
    }
    return true;
}

HINTERNET openWinHttpSession(const std::wstring& userAgent) {
    HINTERNET hSession = WinHttpOpen(
        userAgent.c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0);
    if (hSession == nullptr) {
        hSession = WinHttpOpen(
            userAgent.c_str(),
            WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0);
    }
    if (hSession != nullptr) {
        WinHttpSetTimeouts(hSession, 8000, 8000, 10000, 15000);
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
        if (!WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols))) {
            protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
        }
#else
        DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
        WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protocols, sizeof(protocols));
#endif
    }
    return hSession;
}

bool queryHeaderWide(HINTERNET hRequest, DWORD infoLevel, std::wstring& out) {
    DWORD size = 0;
    WinHttpQueryHeaders(hRequest, infoLevel, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
        return false;
    }
    std::wstring buf(size / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryHeaders(
            hRequest, infoLevel, WINHTTP_HEADER_NAME_BY_INDEX, buf.data(), &size, WINHTTP_NO_HEADER_INDEX)) {
        return false;
    }
    const size_t len = wcsnlen(buf.c_str(), buf.size());
    buf.resize(len);
    out = std::move(buf);
    return true;
}

bool httpGetHttps(
    std::string_view initialUrl,
    bool requireOfficialHost,
    const std::wstring& extraHeaders,
    const std::wstring& userAgent,
    size_t maxBytes,
    const std::function<bool(const void* data, size_t len, uint64_t totalRead, uint64_t contentLength)>& onChunk,
    DWORD& httpStatusOut,
    std::string& errorOut) {
    httpStatusOut = 0;
    std::string currentUrl(initialUrl);

    WinHttpGuard hSession(openWinHttpSession(userAgent));
    if (!hSession) {
        errorOut = "Could not initialize Windows HTTP client";
        return false;
    }

    for (int hop = 0; hop <= kMaxRedirects; ++hop) {
        if (requireOfficialHost && !isOfficialReleaseUrl(currentUrl)) {
            errorOut = "Blocked redirect to non-official URL";
            return false;
        }

        CrackedUrl cracked;
        if (!crackHttpsUrl(currentUrl, cracked)) {
            errorOut = "Invalid HTTPS URL";
            return false;
        }

        WinHttpGuard hConnect(WinHttpConnect(hSession, cracked.host.c_str(), cracked.port, 0));
        if (!hConnect) {
            errorOut = "Could not connect to server";
            return false;
        }

        WinHttpGuard hRequest(WinHttpOpenRequest(
            hConnect,
            L"GET",
            cracked.pathAndQuery.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE));
        if (!hRequest) {
            errorOut = "Could not open HTTPS request";
            return false;
        }

        // Disable automatic redirects so every redirect hop is explicitly validated for HTTPS & official host.
        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        const wchar_t* hdrs = extraHeaders.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : extraHeaders.c_str();
        const DWORD hdrLen = extraHeaders.empty() ? 0u : static_cast<DWORD>(extraHeaders.size());
        if (!WinHttpSendRequest(hRequest, hdrs, hdrLen, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
            !WinHttpReceiveResponse(hRequest, nullptr)) {
            errorOut = "Network request failed (check your internet connection)";
            return false;
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        if (!WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &statusCode,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX)) {
            errorOut = "Could not read HTTP response status";
            return false;
        }
        httpStatusOut = statusCode;

        if (statusCode == 301 || statusCode == 302 || statusCode == 303 || statusCode == 307 || statusCode == 308) {
            if (hop == kMaxRedirects) {
                errorOut = "Too many HTTP redirects";
                return false;
            }
            std::wstring locWide;
            if (!queryHeaderWide(hRequest, WINHTTP_QUERY_LOCATION, locWide) || locWide.empty()) {
                errorOut = "Redirect response missing Location header";
                return false;
            }
            currentUrl = wideToUtf8(locWide);
            continue;
        }

        if (statusCode != 200) {
            errorOut = "Server returned HTTP " + std::to_string(statusCode);
            return false;
        }

        uint64_t contentLength = 0;
        std::wstring clWide;
        if (queryHeaderWide(hRequest, WINHTTP_QUERY_CONTENT_LENGTH, clWide)) {
            const std::string clUtf8 = wideToUtf8(clWide);
            uint64_t parsedLen = 0;
            const auto [ptr, ec] = std::from_chars(clUtf8.data(), clUtf8.data() + clUtf8.size(), parsedLen);
            if (ec == std::errc{} && ptr == clUtf8.data() + clUtf8.size()) {
                contentLength = parsedLen;
            }
        }
        if (contentLength > maxBytes) {
            errorOut = "Download exceeds maximum allowed size";
            return false;
        }

        std::vector<uint8_t> buf(65536);
        uint64_t totalRead = 0;
        for (;;) {
            DWORD avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
                errorOut = "Connection interrupted while reading response";
                return false;
            }
            if (avail == 0) {
                break;
            }
            const DWORD toRead = static_cast<DWORD>(std::min<size_t>(avail, buf.size()));
            DWORD readNow = 0;
            if (!WinHttpReadData(hRequest, buf.data(), toRead, &readNow)) {
                errorOut = "Failed while reading response data";
                return false;
            }
            if (readNow == 0) {
                break;
            }
            totalRead += readNow;
            if (totalRead > maxBytes) {
                errorOut = "Download exceeded maximum allowed size";
                return false;
            }
            if (!onChunk(buf.data(), readNow, totalRead, contentLength)) {
                if (errorOut.empty()) {
                    errorOut = "Failed to process downloaded data";
                }
                return false;
            }
        }
        return true;
    }

    errorOut = "Too many HTTP redirects";
    return false;
}

bool downloadOfficialFile(
    std::string_view url,
    const std::wstring& destPath,
    size_t maxBytes,
    const std::wstring& userAgent,
    const std::function<void(uint64_t downloaded, uint64_t total)>& onProgress,
    std::string& errorOut) {
    const std::wstring longDest = toLongPath(destPath);
    HANDLE hFile = CreateFileW(
        longDest.c_str(),
        GENERIC_WRITE,
        0,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        errorOut = "Could not create temporary download file";
        return false;
    }

    DWORD status = 0;
    const bool ok = httpGetHttps(
        url,
        true,
        L"",
        userAgent,
        maxBytes,
        [&](const void* data, size_t len, uint64_t totalRead, uint64_t contentLength) -> bool {
            const auto* ptr = static_cast<const uint8_t*>(data);
            size_t rem = len;
            while (rem > 0) {
                DWORD written = 0;
                if (!WriteFile(hFile, ptr, static_cast<DWORD>(rem), &written, nullptr) || written == 0) {
                    errorOut = "Failed writing downloaded update to disk";
                    return false;
                }
                ptr += written;
                rem -= written;
            }
            if (onProgress) {
                onProgress(totalRead, contentLength);
            }
            return true;
        },
        status,
        errorOut);

    if (ok) {
        FlushFileBuffers(hFile);
    }
    CloseHandle(hFile);
    if (!ok) {
        DeleteFileW(longDest.c_str());
    }
    return ok;
}

std::wstring getTempDirW() {
    std::wstring buf(MAX_PATH + 1, L'\0');
    DWORD len = GetTempPathW(static_cast<DWORD>(buf.size()), buf.data());
    if (len == 0) {
        return {};
    }
    if (len >= buf.size()) {
        buf.resize(len + 1);
        len = GetTempPathW(static_cast<DWORD>(buf.size()), buf.data());
    }
    buf.resize(len);
    while (buf.size() > 3 && (buf.back() == L'\\' || buf.back() == L'/')) {
        buf.pop_back();
    }
    return buf;
}

std::wstring parentDirOf(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return {};
    }
    if (pos == 2 && path[1] == L':') {
        return path.substr(0, 3);
    }
    return path.substr(0, pos);
}

bool removeDirectoryTree(const std::wstring& dirPath) {
    const std::wstring longDir = toLongPath(dirPath);
    const DWORD attrs = GetFileAttributesW(longDir.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return DeleteFileW(longDir.c_str()) != FALSE;
    }

    std::wstring pattern = longDir;
    if (!pattern.empty() && pattern.back() != L'\\') {
        pattern.push_back(L'\\');
    }
    pattern.push_back(L'*');

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            std::wstring child = dirPath;
            if (!child.empty() && child.back() != L'\\') {
                child.push_back(L'\\');
            }
            child += fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                removeDirectoryTree(child);
            } else {
                const std::wstring longChild = toLongPath(child);
                SetFileAttributesW(longChild.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(longChild.c_str());
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
    return RemoveDirectoryW(longDir.c_str()) != FALSE;
}

std::wstring locateExtractedPayloadDir(const std::wstring& extractRoot) {
    const std::wstring directExe = extractRoot + L"\\Searcher.exe";
    if (GetFileAttributesW(toLongPath(directExe).c_str()) != INVALID_FILE_ATTRIBUTES) {
        return extractRoot;
    }

    std::wstring pattern = toLongPath(extractRoot + L"\\*");
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return {};
    }
    std::wstring foundDir;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
            continue;
        }
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            const std::wstring candidateDir = extractRoot + L"\\" + fd.cFileName;
            const std::wstring candidateExe = candidateDir + L"\\Searcher.exe";
            if (GetFileAttributesW(toLongPath(candidateExe).c_str()) != INVALID_FILE_ATTRIBUTES) {
                foundDir = candidateDir;
                break;
            }
        }
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    return foundDir;
}

bool isSafeBatchPath(const std::wstring& path) {
    if (path.empty()) {
        return false;
    }
    for (wchar_t ch : path) {
        if (ch < 0x20 || ch == L'"' || ch == L'%' || ch == L'!' ||
            ch == L'&' || ch == L'|' || ch == L'<' || ch == L'>' || ch == L'^') {
            return false;
        }
    }
    return true;
}

bool extractZipWithTar(const std::wstring& zipPath, const std::wstring& destDir, std::string& errorOut) {
    std::wstring sysDir(MAX_PATH, L'\0');
    UINT len = GetSystemDirectoryW(sysDir.data(), static_cast<UINT>(sysDir.size()));
    if (len == 0 || len >= sysDir.size()) {
        errorOut = "Could not locate Windows System32 directory";
        return false;
    }
    sysDir.resize(len);
    const std::wstring tarExe = sysDir + L"\\tar.exe";
    if (GetFileAttributesW(tarExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        errorOut = "Windows tar.exe is not available to extract the update package";
        return false;
    }

    std::wstring cmdLine = L"\"" + tarExe + L"\" -xf \"" + zipPath + L"\" -C \"" + destDir + L"\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    if (!CreateProcessW(
            tarExe.c_str(),
            cmdBuf.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW,
            nullptr,
            destDir.c_str(),
            &si,
            &pi)) {
        errorOut = "Could not start tar.exe to extract update package";
        return false;
    }

    const DWORD waitRes = WaitForSingleObject(pi.hProcess, 60000);
    DWORD exitCode = 1;
    if (waitRes == WAIT_OBJECT_0) {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    } else {
        TerminateProcess(pi.hProcess, 1);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (waitRes != WAIT_OBJECT_0 || exitCode != 0) {
        errorOut = "Failed to extract downloaded update archive";
        return false;
    }
    return true;
}

}  // namespace

SemVer parseSemVer(std::string_view text) {
    SemVer out;
    text = trimSv(text);
    if (text.empty()) {
        return out;
    }
    if (text.front() == 'v' || text.front() == 'V') {
        text.remove_prefix(1);
    }
    if (text.empty()) {
        return out;
    }

    int parts[3]{0, 0, 0};
    size_t pos = 0;
    for (int i = 0; i < 3; ++i) {
        const size_t dot = (i < 2) ? text.find('.', pos) : text.size();
        if (i < 2 && dot == std::string_view::npos) {
            return out;
        }
        const std::string_view part = text.substr(pos, dot - pos);
        if (part.empty() || part.size() > 9) {
            return out;
        }
        for (unsigned char c : part) {
            if (c < '0' || c > '9') {
                return out;
            }
        }
        int val = 0;
        const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), val);
        if (ec != std::errc{} || ptr != part.data() + part.size() || val < 0) {
            return out;
        }
        parts[i] = val;
        if (i < 2) {
            pos = dot + 1;
        }
    }

    out.major = parts[0];
    out.minor = parts[1];
    out.patch = parts[2];
    out.valid = true;
    return out;
}

bool isNewerVersion(std::string_view current, std::string_view candidate) {
    const SemVer cur = parseSemVer(current);
    const SemVer cand = parseSemVer(candidate);
    if (!cur.valid || !cand.valid) {
        return false;
    }
    if (cand.major != cur.major) return cand.major > cur.major;
    if (cand.minor != cur.minor) return cand.minor > cur.minor;
    return cand.patch > cur.patch;
}

bool isOfficialReleaseUrl(std::string_view url) {
    if (url.empty() || url.size() > 2048) {
        return false;
    }
    for (unsigned char c : url) {
        if (c <= 0x20u || c == 0x7Fu || c == '"' || c == '\'' || c == '\\' || c == '<' || c == '>') {
            return false;
        }
    }
    static constexpr std::string_view kAllowedPrefixes[] = {
        "https://github.com/",
        "https://objects.githubusercontent.com/",
        "https://release-assets.githubusercontent.com/"
    };
    for (std::string_view prefix : kAllowedPrefixes) {
        if (startsWithInsensitive(url, prefix) && url.size() > prefix.size()) {
            return true;
        }
    }
    return false;
}

UpdateInfo parseGitHubReleaseJson(std::string_view jsonText, std::string_view currentVersion) {
    UpdateInfo info;
    info.currentVersion = std::string(currentVersion);

    auto parsed = Json::parse(jsonText);
    if (!parsed || !parsed->isObject()) {
        info.status = "error";
        info.error = "Invalid GitHub release JSON";
        return info;
    }

    const Json& root = *parsed;
    if (root.at("draft").asBool(false) || root.at("prerelease").asBool(false)) {
        info.status = "up_to_date";
        return info;
    }

    const std::string tagName = std::string(trimSv(root.at("tag_name").asString()));
    const SemVer latestVer = parseSemVer(tagName);
    if (!latestVer.valid) {
        info.status = "error";
        info.error = "Release tag is not a valid stable semantic version";
        return info;
    }

    info.latestVersion = std::to_string(latestVer.major) + "." +
                         std::to_string(latestVer.minor) + "." +
                         std::to_string(latestVer.patch);

    info.releaseNotes = root.at("body").asString();
    if (info.releaseNotes.size() > kMaxReleaseNotesChars) {
        info.releaseNotes.resize(kMaxReleaseNotesChars);
    }

    const std::string htmlUrl = root.at("html_url").asString();
    if (!htmlUrl.empty()) {
        if (!isOfficialReleaseUrl(htmlUrl)) {
            info.status = "error";
            info.error = "Release page URL is not an official GitHub HTTPS URL";
            return info;
        }
        info.releaseUrl = htmlUrl;
    }

    if (!isNewerVersion(currentVersion, info.latestVersion)) {
        info.status = "up_to_date";
        return info;
    }

    const Json& assets = root.at("assets");
    if (!assets.isArray()) {
        info.status = "error";
        info.error = "Release does not contain downloadable assets";
        return info;
    }

    for (const auto& item : assets.asArray()) {
        if (!item.isObject()) {
            continue;
        }
        const std::string name = item.at("name").asString();
        const std::string dlUrl = item.at("browser_download_url").asString();
        if (!isSafeAssetName(name)) {
            continue;
        }
        if (endsWithInsensitive(name, "win64-portable.zip")) {
            if (!isOfficialReleaseUrl(dlUrl)) {
                info.status = "error";
                info.error = "Portable update asset URL is not an official GitHub HTTPS URL";
                return info;
            }
            info.assetName = name;
            info.assetUrl = dlUrl;
        } else if (equalsInsensitive(name, "SHA256SUMS.txt")) {
            if (!isOfficialReleaseUrl(dlUrl)) {
                info.status = "error";
                info.error = "SHA256SUMS.txt URL is not an official GitHub HTTPS URL";
                return info;
            }
            info.sha256Url = dlUrl;
        }
    }

    if (info.assetUrl.empty() || info.sha256Url.empty()) {
        info.status = "error";
        info.error = "Release is missing verified portable ZIP or SHA256SUMS.txt";
        return info;
    }

    info.status = "available";
    return info;
}

std::optional<std::string> parseSha256Sums(std::string_view content, std::string_view targetFileName) {
    if (content.empty() || targetFileName.empty()) {
        return std::nullopt;
    }
    if (content.size() >= 3 &&
        static_cast<unsigned char>(content[0]) == 0xEF &&
        static_cast<unsigned char>(content[1]) == 0xBB &&
        static_cast<unsigned char>(content[2]) == 0xBF) {
        content.remove_prefix(3);
    }

    // Compare against leaf filename of targetFileName as well
    auto leafOf = [](std::string_view p) -> std::string_view {
        const size_t sep = p.find_last_of("\\/");
        return (sep == std::string_view::npos) ? p : p.substr(sep + 1);
    };
    const std::string_view targetLeaf = leafOf(trimSv(targetFileName));
    if (targetLeaf.empty()) {
        return std::nullopt;
    }

    size_t pos = 0;
    while (pos < content.size()) {
        size_t eol = content.find('\n', pos);
        if (eol == std::string_view::npos) {
            eol = content.size();
        }
        std::string_view line = trimSv(content.substr(pos, eol - pos));
        pos = (eol < content.size()) ? (eol + 1) : content.size();

        if (line.empty() || line.front() == '#') {
            continue;
        }

        // Split first whitespace-delimited token (64-char hex digest) and remainder (filename)
        size_t ws = 0;
        while (ws < line.size() && !std::isspace(static_cast<unsigned char>(line[ws]))) {
            ++ws;
        }
        if (ws != 64 || ws >= line.size()) {
            continue;
        }

        const std::string_view hashPart = line.substr(0, 64);
        bool allHex = true;
        for (char c : hashPart) {
            if (!isHexChar(c)) {
                allHex = false;
                break;
            }
        }
        if (!allHex) {
            continue;
        }

        std::string_view filePart = trimSv(line.substr(ws));
        if (!filePart.empty() && filePart.front() == '*') {
            filePart.remove_prefix(1);
            filePart = trimSv(filePart);
        }
        if (filePart.empty()) {
            continue;
        }

        if (equalsInsensitive(filePart, targetFileName) ||
            equalsInsensitive(leafOf(filePart), targetLeaf)) {
            std::string lowerHash;
            lowerHash.reserve(64);
            for (char c : hashPart) {
                lowerHash.push_back(toLowerAscii(c));
            }
            return lowerHash;
        }
    }

    return std::nullopt;
}

std::optional<std::string> computeFileSha256Hex(const std::wstring& filePath) {
    if (filePath.empty()) {
        return std::nullopt;
    }
    const std::wstring longPath = toLongPath(filePath);
    HANDLE hFile = CreateFileW(
        longPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }

    struct HandleGuard {
        HANDLE h = INVALID_HANDLE_VALUE;
        ~HandleGuard() {
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        }
    } fileGuard{hFile};

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) {
        return std::nullopt;
    }
    struct AlgGuard {
        BCRYPT_ALG_HANDLE h = nullptr;
        ~AlgGuard() {
            if (h != nullptr) BCryptCloseAlgorithmProvider(h, 0);
        }
    } algGuard{hAlg};

    DWORD hashObjSize = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(
            hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&hashObjSize), sizeof(hashObjSize), &cbData, 0) < 0 ||
        hashObjSize == 0) {
        return std::nullopt;
    }

    std::vector<UCHAR> hashObj(hashObjSize);
    BCRYPT_HASH_HANDLE hHash = nullptr;
    if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), hashObjSize, nullptr, 0, 0) < 0) {
        return std::nullopt;
    }
    struct HashGuard {
        BCRYPT_HASH_HANDLE h = nullptr;
        ~HashGuard() {
            if (h != nullptr) BCryptDestroyHash(h);
        }
    } hashGuard{hHash};

    std::vector<UCHAR> chunk(65536);
    for (;;) {
        DWORD readNow = 0;
        if (!ReadFile(hFile, chunk.data(), static_cast<DWORD>(chunk.size()), &readNow, nullptr)) {
            return std::nullopt;
        }
        if (readNow == 0) {
            break;
        }
        if (BCryptHashData(hHash, chunk.data(), readNow, 0) < 0) {
            return std::nullopt;
        }
    }

    std::array<UCHAR, 32> digest{};
    if (BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) {
        return std::nullopt;
    }

    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(64);
    for (UCHAR b : digest) {
        hex.push_back(kHex[(b >> 4) & 0x0Fu]);
        hex.push_back(kHex[b & 0x0Fu]);
    }
    return hex;
}

bool verifySha256Match(std::string_view expectedHex, std::string_view actualHex) {
    if (expectedHex.size() != 64 || actualHex.size() != 64) {
        return false;
    }
    unsigned char diff = 0;
    for (size_t i = 0; i < 64; ++i) {
        if (!isHexChar(expectedHex[i]) || !isHexChar(actualHex[i])) {
            return false;
        }
        const unsigned char a = static_cast<unsigned char>(toLowerAscii(expectedHex[i]));
        const unsigned char b = static_cast<unsigned char>(toLowerAscii(actualHex[i]));
        diff |= static_cast<unsigned char>(a ^ b);
    }
    return diff == 0;
}

UpdateInfo checkForUpdates(std::string_view githubRepo, std::string_view currentVersion) {
    UpdateInfo info;
    info.currentVersion = std::string(currentVersion);

    if (!isValidGithubRepo(githubRepo)) {
        info.status = "unconfigured";
        info.error = "Update repository is not configured in this build";
        return info;
    }

    const std::string apiUrl = "https://api.github.com/repos/" + std::string(githubRepo) + "/releases/latest";
    const std::wstring userAgent = L"Searcher/" + utf8ToWide(currentVersion.empty() ? "1.0.0" : currentVersion);
    const std::wstring headers =
        L"Accept: application/vnd.github+json\r\n"
        L"X-GitHub-Api-Version: 2022-11-28\r\n";

    std::string responseBody;
    DWORD statusCode = 0;
    std::string err;
    const bool ok = httpGetHttps(
        apiUrl,
        false,
        headers,
        userAgent,
        kMaxApiResponseBytes,
        [&](const void* data, size_t len, uint64_t, uint64_t) -> bool {
            responseBody.append(static_cast<const char*>(data), len);
            return true;
        },
        statusCode,
        err);

    if (!ok) {
        info.status = "error";
        if (statusCode == 404) {
            info.error = "No published releases found yet";
        } else if (statusCode == 403 || statusCode == 429) {
            info.error = "GitHub API rate limit reached — please try again later";
        } else {
            info.error = err.empty() ? "Could not check for updates" : err;
        }
        return info;
    }

    return parseGitHubReleaseJson(responseBody, currentVersion);
}

bool downloadAndStagePortableUpdate(
    const UpdateInfo& info,
    const std::wstring& targetExePath,
    const UpdateProgressCallback& progress,
    std::string& errorOut) {
    auto report = [&](const std::string& stage, int pct, const std::string& msg) {
        if (progress) {
            progress(stage, pct, msg);
        }
    };

    if (info.status != "available" || !parseSemVer(info.latestVersion).valid) {
        errorOut = "No valid update release specified";
        return false;
    }
    if (!isSafeAssetName(info.assetName) ||
        !isOfficialReleaseUrl(info.assetUrl) ||
        !isOfficialReleaseUrl(info.sha256Url)) {
        errorOut = "Update package failed official URL or filename validation";
        return false;
    }

    const std::wstring targetDir = parentDirOf(targetExePath);
    if (targetDir.empty() || !isSafeBatchPath(targetDir)) {
        errorOut = "Unsupported target installation directory path";
        return false;
    }

    const std::wstring tempRoot = getTempDirW();
    if (tempRoot.empty()) {
        errorOut = "Could not locate Windows temporary directory";
        return false;
    }

    const std::wstring stageDir = tempRoot + L"\\Searcher-Update-" + utf8ToWide(info.latestVersion);
    if (!isSafeBatchPath(stageDir)) {
        errorOut = "Unsupported temporary staging directory path";
        return false;
    }

    removeDirectoryTree(stageDir);
    if (!ensureDirExists(stageDir)) {
        errorOut = "Could not create update staging directory";
        return false;
    }

    const std::wstring userAgent = L"Searcher/" + utf8ToWide(info.currentVersion.empty() ? "1.0.0" : info.currentVersion);
    const std::wstring sumsPath = stageDir + L"\\SHA256SUMS.txt";
    const std::wstring zipPath = stageDir + L"\\" + utf8ToWide(info.assetName);

    report("downloading", 2, "Downloading checksum manifest...");
    if (!downloadOfficialFile(info.sha256Url, sumsPath, kMaxSumsFileBytes, userAgent, nullptr, errorOut)) {
        removeDirectoryTree(stageDir);
        return false;
    }

    auto sumsText = readFileText(sumsPath);
    if (!sumsText.has_value()) {
        errorOut = "Could not read downloaded SHA256SUMS.txt";
        removeDirectoryTree(stageDir);
        return false;
    }
    auto expectedHash = parseSha256Sums(*sumsText, info.assetName);
    if (!expectedHash.has_value()) {
        errorOut = "SHA256SUMS.txt does not contain a checksum for " + info.assetName;
        removeDirectoryTree(stageDir);
        return false;
    }

    report("downloading", 5, "Downloading Searcher " + info.latestVersion + "...");
    int lastPct = 5;
    if (!downloadOfficialFile(
            info.assetUrl,
            zipPath,
            kMaxPackageBytes,
            userAgent,
            [&](uint64_t downloaded, uint64_t total) {
                int pct = 5;
                if (total > 0) {
                    pct = 5 + static_cast<int>((downloaded * 75ULL) / total);
                    pct = std::clamp(pct, 5, 80);
                }
                if (pct >= lastPct + 2 || pct == 80) {
                    lastPct = pct;
                    report("downloading", pct, "Downloading update (" + std::to_string(pct) + "%)...");
                }
            },
            errorOut)) {
        removeDirectoryTree(stageDir);
        return false;
    }

    report("verifying", 82, "Verifying SHA-256 integrity...");
    auto actualHash = computeFileSha256Hex(zipPath);
    if (!actualHash.has_value() || !verifySha256Match(*expectedHash, *actualHash)) {
        errorOut = "SHA-256 checksum verification failed; update aborted";
        removeDirectoryTree(stageDir);
        return false;
    }

    const std::wstring extractDir = stageDir + L"\\extracted";
    if (!ensureDirExists(extractDir)) {
        errorOut = "Could not create extraction directory";
        removeDirectoryTree(stageDir);
        return false;
    }

    report("extracting", 90, "Extracting update files...");
    if (!extractZipWithTar(zipPath, extractDir, errorOut)) {
        removeDirectoryTree(stageDir);
        return false;
    }

    const std::wstring payloadDir = locateExtractedPayloadDir(extractDir);
    if (payloadDir.empty() || !isSafeBatchPath(payloadDir)) {
        errorOut = "Update package does not contain Searcher.exe";
        removeDirectoryTree(stageDir);
        return false;
    }

    auto canWriteToDirectory = [](const std::wstring& dir) -> bool {
        const std::wstring probe = dir + L"\\.searcher_write_probe.tmp";
        HANDLE h = CreateFileW(
            toLongPath(probe).c_str(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            return false;
        }
        CloseHandle(h);
        return true;
    };

    report("restarting", 98, "Launching updater and restarting Searcher...");

    const std::wstring payloadExe = payloadDir + L"\\Searcher.exe";
    const DWORD pid = GetCurrentProcessId();
    const std::wstring args = L"--apply-update " + std::to_wstring(pid) +
                              L" \"" + targetDir + L"\" \"" + stageDir + L"\"";

    bool launched = false;
    if (canWriteToDirectory(targetDir)) {
        std::wstring cmdLine = L"\"" + payloadExe + L"\" " + args;
        std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
        cmdBuf.push_back(L'\0');

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(
                payloadExe.c_str(),
                cmdBuf.data(),
                nullptr,
                nullptr,
                FALSE,
                0,
                nullptr,
                payloadDir.c_str(),
                &si,
                &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            launched = true;
        }
    } else {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.lpVerb = L"runas";
        sei.lpFile = payloadExe.c_str();
        sei.lpParameters = args.c_str();
        sei.lpDirectory = payloadDir.c_str();
        sei.nShow = SW_SHOWNORMAL;
        launched = (ShellExecuteExW(&sei) != FALSE);
    }

    if (!launched) {
        errorOut = "Could not launch extracted updater";
        removeDirectoryTree(stageDir);
        return false;
    }

    report("restarting", 100, "Restarting to finish update...");
    return true;
}

bool applyStagedPortableUpdate(
    unsigned long parentPid,
    const std::wstring& targetDir,
    const std::wstring& stageDir) {
    if (targetDir.empty()) {
        return false;
    }

    if (parentPid != 0) {
        HANDLE hParent = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(parentPid));
        if (hParent != nullptr) {
            WaitForSingleObject(hParent, 30000);
            CloseHandle(hParent);
        }
    }
    Sleep(250);

    const std::wstring selfExe = getExePath();
    const std::wstring selfDir = parentDirOf(selfExe);
    if (selfExe.empty() || selfDir.empty()) {
        return false;
    }

    const std::wstring targetExe = targetDir + L"\\Searcher.exe";
    const std::wstring backupExe = targetDir + L"\\Searcher.exe.bak";
    const std::wstring longTarget = toLongPath(targetExe);
    const std::wstring longBackup = toLongPath(backupExe);
    const std::wstring longSelf = toLongPath(selfExe);

    DeleteFileW(longBackup.c_str());

    bool backedUp = false;
    if (GetFileAttributesW(longTarget.c_str()) != INVALID_FILE_ATTRIBUTES) {
        for (int attempt = 0; attempt < 40; ++attempt) {
            if (MoveFileExW(longTarget.c_str(), longBackup.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                backedUp = true;
                break;
            }
            Sleep(250);
        }
        if (!backedUp) {
            return false;
        }
    }

    bool copied = false;
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (CopyFileW(longSelf.c_str(), longTarget.c_str(), FALSE)) {
            copied = true;
            break;
        }
        Sleep(200);
    }

    auto launchRelaunched = [&](bool withCleanup) {
        std::wstring relaunchCmd = L"\"" + targetExe + L"\" --relaunch";
        if (withCleanup && !stageDir.empty()) {
            relaunchCmd += L" --cleanup-update \"" + stageDir + L"\"";
        }
        std::vector<wchar_t> cmdBuf(relaunchCmd.begin(), relaunchCmd.end());
        cmdBuf.push_back(L'\0');
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(
                targetExe.c_str(),
                cmdBuf.data(),
                nullptr,
                nullptr,
                FALSE,
                0,
                nullptr,
                targetDir.c_str(),
                &si,
                &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    };

    if (!copied) {
        if (backedUp) {
            MoveFileExW(longBackup.c_str(), longTarget.c_str(), MOVEFILE_REPLACE_EXISTING);
        }
        launchRelaunched(false);
        return false;
    }

    // Update accompanying documentation files only; never touch data/, portable.flag,
    // settings.json, frecency.json, index.bin, or webview2/.
    static constexpr const wchar_t* kDocFiles[] = {
        L"LICENSE",
        L"THIRD_PARTY_NOTICES.md",
        L"CHANGELOG.md",
        L"README.txt"
    };
    for (const wchar_t* doc : kDocFiles) {
        const std::wstring srcDoc = selfDir + L"\\" + doc;
        if (GetFileAttributesW(toLongPath(srcDoc).c_str()) != INVALID_FILE_ATTRIBUTES) {
            const std::wstring dstDoc = targetDir + L"\\" + doc;
            CopyFileW(toLongPath(srcDoc).c_str(), toLongPath(dstDoc).c_str(), FALSE);
        }
    }

    if (backedUp) {
        DeleteFileW(longBackup.c_str());
    }

    launchRelaunched(true);
    return true;
}

void scheduleUpdateCleanup(const std::wstring& stageDir) {
    if (stageDir.empty()) {
        return;
    }
    const std::wstring tempRoot = getTempDirW();
    if (tempRoot.empty()) {
        return;
    }
    const std::wstring expectedPrefix = tempRoot + L"\\Searcher-Update-";
    if (stageDir.size() <= expectedPrefix.size() ||
        _wcsnicmp(stageDir.c_str(), expectedPrefix.c_str(), expectedPrefix.size()) != 0 ||
        stageDir.find(L"..") != std::wstring::npos) {
        return;
    }

    std::thread([stageDir]() {
        Sleep(1500);
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (removeDirectoryTree(stageDir)) {
                break;
            }
            Sleep(500);
        }
    }).detach();
}

}  // namespace searcher
