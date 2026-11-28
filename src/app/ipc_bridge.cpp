#include "app/ipc_bridge.hpp"

#include "app_version.hpp"
#include "shell/preview_provider.hpp"
#include "shell/shell_actions.hpp"
#include "shell/startup_manager.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <optional>
#include <shared_mutex>
#include <utility>
#include <vector>

namespace searcher {
namespace {

std::string trimCopy(std::string_view sv) {
    size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

SortField parseSortField(std::string_view s) {
    if (s == "name") return SortField::Name;
    if (s == "path") return SortField::Path;
    if (s == "size") return SortField::Size;
    if (s == "modified") return SortField::Modified;
    if (s == "type") return SortField::Type;
    return SortField::Relevance;
}

std::string phaseFromState(const IndexStatus& st) {
    switch (st.state) {
        case IndexState::Idle:
            return "idle";
        case IndexState::LoadingCache:
            return "initializing";
        case IndexState::Indexing:
            return "indexing";
        case IndexState::Ready:
            return "ready";
        case IndexState::Error:
            return "error";
    }
    return st.stateText;
}

Json pinnedFoldersToJson(const std::vector<PinnedFolder>& pins) {
    Json arr = Json::array();
    for (const auto& p : pins) {
        Json item = Json::object();
        item["path"] = Json(p.path);
        item["label"] = Json(p.label);
        arr.push_back(std::move(item));
    }
    return arr;
}

std::string extractLeafLabel(std::string_view path) {
    while (path.size() > 3 && (path.back() == '\\' || path.back() == '/')) {
        path.remove_suffix(1);
    }
    const size_t pos = path.find_last_of("\\/");
    if (pos == std::string_view::npos || pos + 1 >= path.size()) {
        return std::string(path);
    }
    return std::string(path.substr(pos + 1));
}

bool isDriveRootPath(std::string_view path) {
    std::string s = trimCopy(path);
    while (!s.empty() && (s.back() == '\\' || s.back() == '/')) {
        s.pop_back();
    }
    return s.size() == 2 && std::isalpha(static_cast<unsigned char>(s[0])) != 0 && s[1] == ':';
}

Json drivesToJson(const std::vector<DriveInfo>& fixedDrives) {
    Json drives = Json::array();
    for (const auto& d : fixedDrives) {
        Json dj = Json::object();
        dj["letter"] = Json(d.letter);
        dj["label"] = Json(d.label);
        dj["fsType"] = Json(d.fsType);
        dj["isNtfs"] = Json(d.isNtfs);
        dj["totalBytes"] = Json(d.totalBytes);
        dj["freeBytes"] = Json(d.freeBytes);
        drives.push_back(std::move(dj));
    }
    return drives;
}

Json updateInfoToJson(const UpdateInfo& info) {
    Json j = Json::object();
    j["status"] = Json(info.status);
    j["currentVersion"] = Json(info.currentVersion);
    j["latestVersion"] = Json(info.latestVersion);
    j["releaseNotes"] = Json(info.releaseNotes);
    j["releaseUrl"] = Json(info.releaseUrl);
    j["assetName"] = Json(info.assetName);
    j["assetUrl"] = Json(info.assetUrl);
    j["sha256Url"] = Json(info.sha256Url);
    j["error"] = Json(info.error);
    return j;
}

class ModalGuard {
public:
    explicit ModalGuard(IWindowHost& host) : host_(host) {
        host_.beginModal();
    }
    ~ModalGuard() {
        host_.endModal();
    }
    ModalGuard(const ModalGuard&) = delete;
    ModalGuard& operator=(const ModalGuard&) = delete;

private:
    IWindowHost& host_;
};

void appendJsonString(std::string& out, std::string_view s) {
    out.push_back('"');
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    char buf[7];
                    std::snprintf(buf, sizeof(buf), "\\u%04X", static_cast<unsigned int>(c));
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

template <typename T>
void appendJsonInt(std::string& out, T val) {
    char buf[32];
    const auto res = std::to_chars(buf, buf + sizeof(buf), val);
    out.append(buf, res.ptr);
}

void appendJsonDouble(std::string& out, double val) {
    if (!std::isfinite(val)) {
        out += "null";
        return;
    }
    char buf[64];
    const auto res = std::to_chars(buf, buf + sizeof(buf), val);
    out.append(buf, res.ptr);
}

}  // namespace

IpcBridge::IpcBridge(
    IWindowHost& host,
    FileIndex& index,
    FrecencyStore& frecency,
    IndexManager& indexManager,
    SearchEngine& searchEngine,
    AppSettings& settings)
    : host_(host),
      index_(index),
      frecency_(frecency),
      indexManager_(indexManager),
      searchEngine_(searchEngine),
      settings_(settings) {
    bgThread_ = std::thread(&IpcBridge::bgWorkerLoop, this);
}

IpcBridge::~IpcBridge() {
    stop();
}

void IpcBridge::stop() {
    alive_->store(false, std::memory_order_release);
    if (stopping_.exchange(true)) {
        return;
    }
    bgCv_.notify_all();
    if (bgThread_.joinable()) {
        bgThread_.join();
    }
}

void IpcBridge::triggerIndexRebuildAsync() {
    enqueueBgTask([this]() {
        if (!stopping_.load(std::memory_order_acquire)) {
            indexManager_.rebuild();
        }
    });
}

bool IpcBridge::flushSettingsToDisk(const AppSettings& snapshot, uint64_t gen) {
    std::lock_guard<std::mutex> lock(settingsSaveMutex_);
    if (gen < settingsSavedGen_) {
        return true;
    }
    const bool ok = snapshot.saveToDisk();
    if (ok) {
        settingsSavedGen_ = std::max(settingsSavedGen_, gen);
    }
    return ok;
}

void IpcBridge::persistSettingsAsync() {
    if (host_.isWidgetHost()) {
        host_.persistSettingsAsync();
        return;
    }
    uint64_t gen = 0;
    AppSettings snap;
    {
        std::lock_guard<std::mutex> lock(settingsSaveMutex_);
        gen = ++settingsSaveGen_;
        latestSettingsToSave_ = settings_;
        snap = latestSettingsToSave_;
    }
    enqueueBgTask([this, snap = std::move(snap), gen]() {
        flushSettingsToDisk(snap, gen);
    });
}

void IpcBridge::enqueueBgTask(std::function<void()> task) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(bgMutex_);
        bgQueue_.push_back(std::move(task));
    }
    bgCv_.notify_one();
}

void IpcBridge::bgWorkerLoop() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(bgMutex_);
            bgCv_.wait(lock, [this]() {
                return stopping_.load(std::memory_order_acquire) || !bgQueue_.empty();
            });
            if (stopping_.load(std::memory_order_acquire) && bgQueue_.empty()) {
                break;
            }
            task = std::move(bgQueue_.front());
            bgQueue_.pop_front();
        }
        if (task) {
            task();
        }
    }
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
}

Json IpcBridge::indexStatusToJson(const IndexStatus& st) {
    Json j = Json::object();
    const bool busy = (st.state == IndexState::LoadingCache || st.state == IndexState::Indexing);
    j["phase"] = Json(phaseFromState(st));
    j["state"] = Json(st.stateText);
    j["indexedCount"] = Json(static_cast<uint64_t>(st.totalItems));
    j["totalItems"] = Json(static_cast<uint64_t>(st.totalItems));
    j["hydratedItems"] = Json(static_cast<uint64_t>(st.hydratedItems));
    j["totalFileItems"] = Json(static_cast<uint64_t>(st.totalFileItems));
    j["metadataHydrating"] = Json(st.metadataHydrating);
    j["activeLabel"] = Json(st.activeVolume);
    j["activeVolume"] = Json(st.activeVolume);
    j["ready"] = Json(st.state == IndexState::Ready);
    j["indexing"] = Json(busy);
    j["usedNtfs"] = Json(st.usedNtfs);
    j["needsElevationForNtfs"] = Json(st.needsElevationForNtfs);
    j["message"] = Json(st.message);
    j["elapsedMs"] = Json(st.elapsedMs);
    return j;
}

void IpcBridge::sendResponse(int64_t reqId, bool ok, Json data, const std::string& error) {
    Json msg = Json::object();
    msg["type"] = Json("response");
    msg["reqId"] = Json(reqId);
    msg["ok"] = Json(ok);
    if (ok) {
        msg["data"] = std::move(data);
    } else {
        msg["error"] = Json(error.empty() ? "Request failed" : error);
    }
    host_.sendToWeb(msg.dump());
}

void IpcBridge::sendEvent(const std::string& eventName, Json data) {
    Json msg = Json::object();
    msg["type"] = Json("event");
    msg["event"] = Json(eventName);
    msg["data"] = std::move(data);
    host_.sendToWeb(msg.dump());
}

void IpcBridge::emitIndexStatus(const IndexStatus& status) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = indexStatusToJson(status);
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("indexStatus", std::move(p));
        }
    });
}

void IpcBridge::emitWindowShown() {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    host_.postToUiThread([this]() {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("windowShown", Json::object());
        }
    });
}

void IpcBridge::emitWindowModeChanged(const std::string& mode) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["mode"] = Json(mode);
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("windowModeChanged", std::move(p));
        }
    });
}

void IpcBridge::emitSystemThemeChanged(const std::string& theme) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["theme"] = Json(theme);
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("systemThemeChanged", std::move(p));
        }
    });
}

void IpcBridge::emitOpenSettings(const std::string& tab, bool hideOnClose) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["tab"] = Json(tab);
    payload["hideOnClose"] = Json(hideOnClose);
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("openSettings", std::move(p));
        }
    });
}

void IpcBridge::emitSettingsChanged(const AppSettings& settings) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["settings"] = settings.toJson();
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("settingsChanged", std::move(p));
        }
    });
}

void IpcBridge::emitFrecencyChanged() {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    host_.postToUiThread([this]() {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("frecencyChanged", Json::object());
        }
    });
}

void IpcBridge::emitSetSearchQuery(const std::string& query) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["query"] = Json(query);
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("setSearchQuery", std::move(p));
        }
    });
}

void IpcBridge::emitDrivesChanged(const std::vector<DriveInfo>& drives) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["drives"] = drivesToJson(drives);
    host_.postToUiThread([this, p = std::move(payload)]() mutable {
        if (!stopping_.load(std::memory_order_acquire)) {
            sendEvent("drivesChanged", std::move(p));
        }
    });
}

void IpcBridge::emitUpdateAvailable(const UpdateInfo& info) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = updateInfoToJson(info);
    auto alive = alive_;
    host_.postToUiThread([this, alive, p = std::move(payload)]() mutable {
        if (alive->load(std::memory_order_acquire) && !stopping_.load(std::memory_order_acquire)) {
            sendEvent("updateAvailable", std::move(p));
        }
    });
}

void IpcBridge::emitUpdateProgress(const std::string& stage, int percent, const std::string& message) {
    if (stopping_.load(std::memory_order_acquire)) {
        return;
    }
    Json payload = Json::object();
    payload["stage"] = Json(stage);
    payload["percent"] = Json(percent);
    payload["message"] = Json(message);
    auto alive = alive_;
    host_.postToUiThread([this, alive, p = std::move(payload)]() mutable {
        if (alive->load(std::memory_order_acquire) && !stopping_.load(std::memory_order_acquire)) {
            sendEvent("updateProgress", std::move(p));
        }
    });
}

void IpcBridge::handleWebMessage(std::string_view rawJson) {
    auto parsed = Json::parse(rawJson);
    if (!parsed || !parsed->isObject()) {
        return;
    }

    const Json& msg = *parsed;
    const std::string& type = msg.at("type").asString();
    const int64_t reqId = msg.at("reqId").asInt(0);
    const Json& payload = msg.at("payload");

    if (type == "init") {
        handleInit(reqId);
    } else if (type == "search") {
        handleSearch(payload);
    } else if (type == "requestMetadata") {
        handleRequestMetadata(reqId, payload);
    } else if (type == "action") {
        handleAction(reqId, payload);
    } else if (type == "preview") {
        handlePreview(reqId, payload);
    } else if (type == "saveSettings") {
        handleSaveSettings(reqId, payload);
    } else if (type == "resetSettings") {
        handleResetSettings(reqId);
    } else if (type == "exportSettings") {
        handleExportSettings(reqId);
    } else if (type == "importSettings") {
        handleImportSettings(reqId, payload);
    } else if (type == "pickFolder") {
        handlePickFolder(reqId, payload);
    } else if (type == "rebuildIndex") {
        handleRebuildIndex(reqId);
    } else if (type == "clearFrecency") {
        handleClearFrecency(reqId);
    } else if (type == "addRecentSearch") {
        handleAddRecentSearch(payload);
    } else if (type == "togglePin") {
        handleTogglePin(reqId, payload);
    } else if (type == "setWindowMode") {
        handleSetWindowMode(reqId, payload);
    } else if (type == "resizeCompact") {
        handleResizeCompact(payload);
    } else if (type == "windowControl") {
        handleWindowControl(payload);
    } else if (type == "setupElevatedTask") {
        handleSetupElevatedTask(reqId);
    } else if (type == "removeElevatedTask") {
        handleRemoveElevatedTask(reqId);
    } else if (type == "relaunchElevated") {
        handleRelaunchElevated(reqId);
    } else if (type == "getFrecent") {
        handleGetFrecent(reqId, payload);
    } else if (type == "getDrives") {
        handleGetDrives(reqId);
    } else if (type == "widgetControl") {
        handleWidgetControl(reqId, payload);
    } else if (type == "copyText") {
        handleCopyText(reqId, payload);
    } else if (type == "statPath") {
        handleStatPath(reqId, payload);
    } else if (type == "checkForUpdates") {
        handleCheckForUpdates(reqId);
    } else if (type == "installUpdate") {
        handleInstallUpdate(reqId, payload);
    } else if (type == "openExternalUrl") {
        handleOpenExternalUrl(reqId, payload);
    } else if (reqId > 0) {
        sendResponse(reqId, false, Json::object(), "Unknown IPC message type: " + type);
    }
}

void IpcBridge::handleInit(int64_t reqId) {
    enqueueBgTask([this, reqId]() {
        auto fixedDrives = detectFixedDrives();
        const bool taskInstalled = isElevatedTaskInstalled();
        const bool portable = isPortableMode();
        const bool canInstallElevated = isInstalledInProtectedLocation();

        host_.postToUiThread([this, reqId, fixedDrives = std::move(fixedDrives),
                              taskInstalled, portable, canInstallElevated]() {
            if (stopping_.load(std::memory_order_acquire)) {
                return;
            }
            Json data = Json::object();
            data["settings"] = settings_.toJson();
            data["status"] = indexStatusToJson(indexManager_.status());
            data["isElevated"] = Json(isProcessElevated());
            data["elevatedTaskInstalled"] = Json(taskInstalled);
            data["detectedDrives"] = drivesToJson(fixedDrives);
            data["systemTheme"] = Json(host_.systemTheme());
            data["windowMode"] = Json(host_.windowMode());
            data["hotkeyFallbackNotice"] = Json(host_.hotkeyFallbackNotice());
            data["appVersion"] = Json(kAppVersion);
            data["appName"] = Json(kAppName);
            data["githubRepo"] = Json(kAppGithubRepo);
            data["isPortable"] = Json(portable);
            data["canInstallElevatedTask"] = Json(canInstallElevated);

            sendResponse(reqId, true, std::move(data));
            scheduleStartupUpdateCheck();
        });
    });
}

void IpcBridge::handleSearch(const Json& payload) {
    SearchRequest req;
    req.requestId = static_cast<uint64_t>(std::max<int64_t>(0, payload.at("requestId").asInt(0)));
    req.query = payload.at("query").asString();
    req.chipQuery = payload.at("chipQuery").asString();
    req.sortBy = parseSortField(payload.at("sortBy").asString());
    req.sortAsc = payload.at("sortAsc").asBool(false);
    req.limit = host_.isWidgetHost()
        ? std::clamp(settings_.maxResults, 20, 200)
        : std::clamp(settings_.maxResults, 20, 5000);

    latestSearchReqId_.store(req.requestId, std::memory_order_release);

    searchEngine_.searchAsync(req, [this](SearchResponse resp) {
        if (stopping_.load(std::memory_order_acquire) ||
            resp.requestId != latestSearchReqId_.load(std::memory_order_acquire)) {
            return;
        }

        std::string json;
        json.reserve(256 + resp.hits.size() * 256);
        json += R"({"type":"event","event":"searchResults","data":{"requestId":)";
        appendJsonInt(json, resp.requestId);
        json += R"(,"hits":[)";

        for (size_t i = 0; i < resp.hits.size(); ++i) {
            if (i > 0) {
                json.push_back(',');
            }
            const auto& h = resp.hits[i];
            json += R"({"id":)";
            appendJsonInt(json, h.id);
            json += R"(,"name":)";
            appendJsonString(json, h.name);
            json += R"(,"parentPath":)";
            appendJsonString(json, h.parentPath);
            json += R"(,"fullPath":)";
            appendJsonString(json, h.fullPath);
            json += R"(,"ext":)";
            appendJsonString(json, h.ext);
            json += R"(,"isDir":)";
            json += (h.isDir ? "true" : "false");
            json += R"(,"isHidden":)";
            json += (h.isHidden ? "true" : "false");
            json += R"(,"hasMeta":)";
            json += (h.hasMeta ? "true" : "false");
            json += R"(,"size":)";
            appendJsonInt(json, h.size);
            json += R"(,"modified":)";
            appendJsonInt(json, h.modified);
            json += R"(,"spans":[)";
            for (size_t j = 0; j < h.spans.size(); ++j) {
                if (j > 0) {
                    json.push_back(',');
                }
                json.push_back('[');
                appendJsonInt(json, static_cast<uint32_t>(h.spans[j].start));
                json.push_back(',');
                appendJsonInt(json, static_cast<uint32_t>(h.spans[j].len));
                json.push_back(']');
            }
            json += "]}";
        }

        json += R"(],"totalMatches":)";
        appendJsonInt(json, static_cast<uint64_t>(resp.totalMatches));
        json += R"(,"elapsedMs":)";
        appendJsonDouble(json, resp.elapsedMs);
        json += "}}";

        std::wstring wideJson = utf8ToWide(json);
        if (wideJson.empty() ||
            stopping_.load(std::memory_order_acquire) ||
            resp.requestId != latestSearchReqId_.load(std::memory_order_acquire)) {
            return;
        }

        const uint64_t reqId = resp.requestId;
        host_.postToUiThread([this, reqId, w = std::move(wideJson)]() {
            if (!stopping_.load(std::memory_order_acquire) &&
                reqId == latestSearchReqId_.load(std::memory_order_acquire)) {
                host_.sendToWebWide(w);
            }
        });
    });
}

void IpcBridge::handleRequestMetadata(int64_t reqId, const Json& payload) {
    const Json& idsJson = payload.at("ids");
    std::vector<uint32_t> ids;
    if (idsJson.isArray()) {
        const size_t n = std::min<size_t>(idsJson.size(), 500);
        ids.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            const int64_t raw = idsJson.at(i).asInt(-1);
            if (raw >= 0) {
                ids.push_back(static_cast<uint32_t>(raw));
            }
        }
    }

    if (ids.empty()) {
        Json data = Json::object();
        data["items"] = Json::array();
        sendResponse(reqId, true, std::move(data));
        return;
    }

    enqueueBgTask([this, reqId, ids = std::move(ids)]() {
        const auto resolved = indexManager_.resolveMetadataBatch(ids);
        Json items = Json::array();
        items.asArrayMut().reserve(resolved.size());
        for (const auto& item : resolved) {
            Json ij = Json::object();
            ij["id"] = Json(item.id);
            ij["size"] = Json(item.size);
            ij["modified"] = Json(item.modified);
            items.push_back(std::move(ij));
        }
        Json data = Json::object();
        data["items"] = std::move(items);
        host_.postToUiThread([this, reqId, d = std::move(data)]() mutable {
            if (!stopping_.load(std::memory_order_acquire)) {
                sendResponse(reqId, true, std::move(d));
            }
        });
    });
}

void IpcBridge::handleAction(int64_t reqId, const Json& payload) {
    const std::string action = payload.at("action").asString();
    const int64_t rawId = payload.at("id").asInt(-1);
    const bool hasValidId = (rawId >= 0);
    const uint32_t id = hasValidId ? static_cast<uint32_t>(rawId) : 0;
    std::string fullPathUtf8 = trimCopy(payload.at("fullPath").asString());
    bool isDir = payload.at("isDir").asBool(false);

    // Only look up by numeric ID as a fallback if caller did not pass fullPath,
    // because background index rebuilds can renumber numeric IDs.
    if (fullPathUtf8.empty() && hasValidId) {
        std::shared_lock<std::shared_mutex> lock(index_.mutex);
        const auto& entries = index_.entries();
        if (id < entries.size() && !entries[id].isDeleted()) {
            std::string indexedPath = index_.getFullPath(id);
            if (!indexedPath.empty()) {
                fullPathUtf8 = std::move(indexedPath);
                isDir = entries[id].isDir();
            }
        }
    }

    if (fullPathUtf8.empty()) {
        sendResponse(reqId, false, Json::object(), "Item path is empty or no longer indexed");
        return;
    }

    const std::wstring wpath = utf8ToWide(fullPathUtf8);
    const HWND hwnd = host_.hwnd();

    // Hide before launching Explorer/apps so Searcher yields foreground focus cleanly
    const bool isShellLaunch =
        (action == "reveal" || action == "revealParent" || action == "open" || action == "terminal");
    if (settings_.hideAfterAction && isShellLaunch && !host_.isWidgetHost()) {
        host_.handleWindowControl("hide");
    }

    if (isShellLaunch) {
        const bool frecencyEnabled = settings_.frecencyEnabled && !isDriveRootPath(fullPathUtf8);
        enqueueBgTask([this, reqId, action, fullPathUtf8, wpath, isDir, frecencyEnabled]() {
            bool ok = false;
            if (action == "reveal") {
                ok = revealInExplorer(wpath, isDir);
            } else if (action == "revealParent") {
                ok = revealParentInExplorer(wpath);
            } else if (action == "open") {
                ok = openItem(wpath);
            } else if (action == "terminal") {
                ok = openTerminalAt(wpath, isDir);
            }

            if (ok && frecencyEnabled) {
                frecency_.recordAccess(fullPathUtf8);
            }

            host_.postToUiThread([this, reqId, ok, action, frecencyEnabled]() {
                if (stopping_.load(std::memory_order_acquire)) {
                    return;
                }
                if (!ok) {
                    sendResponse(reqId, false, Json::object(), "Action failed: " + action);
                    return;
                }
                if (frecencyEnabled) {
                    host_.onSettingsOrStateMutated(true);
                }
                Json res = Json::object();
                res["ok"] = Json(true);
                sendResponse(reqId, true, std::move(res));
            });

            if (ok && frecencyEnabled && !stopping_.load(std::memory_order_acquire)) {
                frecency_.save();
            }
        });
        return;
    }

    bool ok = false;
    std::optional<uint32_t> deletedId;

    if (action == "copyPath") {
        ok = copyTextToClipboard(hwnd, wpath);
    } else if (action == "copyFile") {
        ok = copyFileToClipboard(hwnd, wpath);
    } else if (action == "properties") {
        ModalGuard modal(host_);
        ok = showPropertiesDialog(hwnd, wpath);
    } else if (action == "delete") {
        {
            ModalGuard modal(host_);
            ok = deleteToRecycleBin(hwnd, wpath);
        }
        if (ok) {
            const std::string lowerTarget = toLowerUtf8(fullPathUtf8);
            std::unique_lock<std::shared_mutex> lock(index_.mutex);
            const auto& entries = index_.entries();
            if (hasValidId && id < entries.size() && !entries[id].isDeleted() &&
                toLowerUtf8(index_.getFullPath(id)) == lowerTarget) {
                index_.markDeleted(id);
                deletedId = id;
            } else if (auto currentId = index_.findByPathLower(lowerTarget); currentId.has_value()) {
                index_.markDeleted(*currentId);
                deletedId = *currentId;
            }
        }
    } else {
        sendResponse(reqId, false, Json::object(), "Unsupported action: " + action);
        return;
    }

    if (!ok) {
        sendResponse(reqId, false, Json::object(),
                     action == "delete" ? "Delete cancelled or failed" : ("Action failed: " + action));
        return;
    }

    Json res = Json::object();
    res["ok"] = Json(true);
    if (action == "delete") {
        res["deletedId"] = Json(deletedId.has_value()
            ? static_cast<int64_t>(*deletedId)
            : static_cast<int64_t>(-1));
    }
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handlePreview(int64_t reqId, const Json& payload) {
    const int64_t rawId = payload.at("id").asInt(-1);
    const std::string fullPathUtf8 = trimCopy(payload.at("fullPath").asString());
    if (rawId < 0 && fullPathUtf8.empty()) {
        sendResponse(reqId, false, Json::object(), "Invalid preview entry id");
        return;
    }
    const uint32_t entryId = (rawId >= 0) ? static_cast<uint32_t>(rawId) : UINT32_MAX;
    const int maxBytes = settings_.previewMaxBytes;

    enqueueBgTask([this, reqId, entryId, fullPathUtf8, maxBytes]() {
        uint32_t resolvedId = entryId;
        if (!fullPathUtf8.empty()) {
            const std::string lowerTarget = toLowerUtf8(fullPathUtf8);
            std::shared_lock<std::shared_mutex> lock(index_.mutex);
            const auto& entries = index_.entries();
            if (resolvedId >= entries.size() || entries[resolvedId].isDeleted() ||
                toLowerUtf8(index_.getFullPath(resolvedId)) != lowerTarget) {
                if (auto found = index_.findByPathLower(lowerTarget); found.has_value()) {
                    resolvedId = *found;
                }
            }
        }

        PreviewData p = buildPreview(index_, resolvedId, maxBytes);
        Json data = Json::object();
        data["id"] = Json(p.id);
        data["kind"] = Json(p.kind);
        data["textContent"] = Json(p.textContent);
        data["truncated"] = Json(p.truncated);
        data["size"] = Json(p.size);
        data["created"] = Json(p.created);
        data["modified"] = Json(p.modified);
        data["attributes"] = Json(p.attributes);
        data["folderItemCount"] = Json(p.folderItemCount);
        data["imageUrl"] = Json(p.imageUrl);

        host_.postToUiThread([this, reqId, d = std::move(data)]() mutable {
            if (!stopping_.load(std::memory_order_acquire)) {
                sendResponse(reqId, true, std::move(d));
            }
        });
    });
}

void IpcBridge::applyAndPersistSettings(
    AppSettings next,
    bool* hotkeyOkOut,
    std::string* hotkeyWarnOut,
    bool preserveLiveBounds,
    bool forceSyncStartup) {
    if (preserveLiveBounds) {
        next.expandedBounds = host_.currentExpandedBounds();
        next.widget.bounds = host_.currentWidgetBounds();
    }

    if (forceSyncStartup || next.runAtStartup != settings_.runAtStartup) {
        setRunAtStartup(next.runAtStartup);
    }

    std::string hotkeyWarning;
    const bool hotkeyOk = host_.applySettings(next, &hotkeyWarning);
    if (!hotkeyOk) {
        next.hotkeyModifiers = settings_.hotkeyModifiers;
        next.hotkeyVk = settings_.hotkeyVk;
        next.hotkeyDisplay = settings_.hotkeyDisplay;
    }
    next.widget.bounds = host_.currentWidgetBounds();

    settings_ = next;
    searchEngine_.updateSettings(settings_);
    host_.onSettingsOrStateMutated(false);

    uint64_t gen = 0;
    AppSettings snap;
    {
        std::lock_guard<std::mutex> lock(settingsSaveMutex_);
        gen = ++settingsSaveGen_;
        latestSettingsToSave_ = settings_;
        snap = latestSettingsToSave_;
    }
    flushSettingsToDisk(snap, gen);

    enqueueBgTask([this, nextSettings = settings_]() {
        if (!stopping_.load(std::memory_order_acquire)) {
            indexManager_.updateSettings(nextSettings);
        }
    });

    if (hotkeyOkOut) *hotkeyOkOut = hotkeyOk;
    if (hotkeyWarnOut) *hotkeyWarnOut = hotkeyWarning;
}

void IpcBridge::handleSaveSettings(int64_t reqId, const Json& payload) {
    const Json& settingsJson = payload.at("settings");
    if (!settingsJson.isObject()) {
        sendResponse(reqId, false, Json::object(), "Invalid settings payload");
        return;
    }

    AppSettings next = AppSettings::fromJson(settingsJson);
    bool hotkeyOk = true;
    std::string hotkeyWarning;
    applyAndPersistSettings(std::move(next), &hotkeyOk, &hotkeyWarning);

    Json res = Json::object();
    res["settings"] = settings_.toJson();
    res["hotkeyRegistered"] = Json(hotkeyOk);
    res["hotkeyWarning"] = Json(hotkeyWarning);
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleResetSettings(int64_t reqId) {
    AppSettings def = AppSettings::defaults();
    applyAndPersistSettings(std::move(def), nullptr, nullptr, false, true);

    Json res = Json::object();
    res["settings"] = settings_.toJson();
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleExportSettings(int64_t reqId) {
    settings_.expandedBounds = host_.currentExpandedBounds();
    settings_.widget.bounds = host_.currentWidgetBounds();
    Json res = Json::object();
    res["jsonText"] = Json(settings_.toJson().dump(2));
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleImportSettings(int64_t reqId, const Json& payload) {
    const std::string& jsonText = payload.at("jsonText").asString();
    std::string parseErr;
    auto parsed = Json::parse(jsonText, &parseErr);
    if (!parsed || !parsed->isObject()) {
        sendResponse(reqId, false, Json::object(),
                     parseErr.empty() ? "Imported settings must be a JSON object" : parseErr);
        return;
    }

    AppSettings imported = AppSettings::fromJson(*parsed);
    applyAndPersistSettings(std::move(imported), nullptr, nullptr, false, true);

    Json res = Json::object();
    res["settings"] = settings_.toJson();
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handlePickFolder(int64_t reqId, const Json& payload) {
    std::wstring title = utf8ToWide(payload.at("title").asString());
    if (title.empty()) {
        title = L"Select Folder";
    }
    std::optional<std::wstring> picked;
    {
        ModalGuard modal(host_);
        picked = pickFolderDialog(host_.hwnd(), title);
    }
    Json res = Json::object();
    res["path"] = Json(picked ? wideToUtf8(*picked) : std::string{});
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleRebuildIndex(int64_t reqId) {
    triggerIndexRebuildAsync();
    Json res = Json::object();
    res["ok"] = Json(true);
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleClearFrecency(int64_t reqId) {
    frecency_.clear();
    frecency_.save();
    host_.onSettingsOrStateMutated(true);
    Json res = Json::object();
    res["ok"] = Json(true);
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleAddRecentSearch(const Json& payload) {
    std::string q = trimCopy(payload.at("query").asString());
    if (q.empty()) {
        return;
    }
    auto& recent = settings_.recentSearches;
    recent.erase(std::remove(recent.begin(), recent.end(), q), recent.end());
    recent.insert(recent.begin(), std::move(q));
    if (recent.size() > 25) {
        recent.resize(25);
    }
    host_.onSettingsOrStateMutated(false);
    host_.persistSettingsAsync();
}

void IpcBridge::handleTogglePin(int64_t reqId, const Json& payload) {
    const std::string path = trimCopy(payload.at("path").asString());
    if (path.empty()) {
        sendResponse(reqId, false, Json::object(), "Pin path cannot be empty");
        return;
    }

    std::string label = trimCopy(payload.at("label").asString());
    if (label.empty()) {
        label = extractLeafLabel(path);
    }

    const std::string pathLower = toLowerUtf8(path);
    auto& pins = settings_.pinnedFolders;
    auto it = std::find_if(pins.begin(), pins.end(), [&](const PinnedFolder& p) {
        return toLowerUtf8(p.path) == pathLower;
    });
    if (it != pins.end()) {
        pins.erase(it);
    } else {
        pins.push_back(PinnedFolder{ path, std::move(label) });
    }
    host_.onSettingsOrStateMutated(false);
    host_.persistSettingsAsync();

    Json res = Json::object();
    res["pinnedFolders"] = pinnedFoldersToJson(pins);
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleSetWindowMode(int64_t reqId, const Json& payload) {
    const std::string& mode = payload.at("mode").asString();
    host_.setWindowMode(mode);
    Json res = Json::object();
    res["mode"] = Json(host_.windowMode());
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleResizeCompact(const Json& payload) {
    const int height = static_cast<int>(payload.at("height").asInt(56));
    host_.resizeCompact(height);
}

void IpcBridge::handleWindowControl(const Json& payload) {
    const std::string& op = payload.at("op").asString();
    host_.handleWindowControl(op);
}

void IpcBridge::handleSetupElevatedTask(int64_t reqId) {
    if (!isInstalledInProtectedLocation()) {
        sendResponse(
            reqId,
            false,
            Json::object(),
            "For security, the elevated startup task can only be installed when Searcher is located in Program Files.");
        return;
    }
    enqueueBgTask([this, reqId]() {
        ModalGuard modal(host_);
        const bool ok = isProcessElevated()
            ? installElevatedTaskSelf()
            : launchElevatedTaskHelper(L"--install-elevated-task");
        const bool installed = isElevatedTaskInstalled();

        host_.postToUiThread([this, reqId, ok, installed]() {
            if (stopping_.load(std::memory_order_acquire)) return;
            if (ok && installed) {
                Json res = Json::object();
                res["ok"] = Json(true);
                res["elevatedTaskInstalled"] = Json(true);
                sendResponse(reqId, true, std::move(res));
            } else {
                sendResponse(reqId, false, Json::object(),
                             "Could not install elevated scheduled task (UAC cancelled or denied)");
            }
        });
    });
}

void IpcBridge::handleRemoveElevatedTask(int64_t reqId) {
    enqueueBgTask([this, reqId]() {
        ModalGuard modal(host_);
        const bool ok = isProcessElevated()
            ? removeElevatedTaskSelf()
            : launchElevatedTaskHelper(L"--remove-elevated-task");
        const bool installed = isElevatedTaskInstalled();

        host_.postToUiThread([this, reqId, ok, installed]() {
            if (stopping_.load(std::memory_order_acquire)) return;
            if (ok && !installed) {
                Json res = Json::object();
                res["ok"] = Json(true);
                res["elevatedTaskInstalled"] = Json(false);
                sendResponse(reqId, true, std::move(res));
            } else {
                sendResponse(reqId, false, Json::object(),
                             "Could not remove elevated scheduled task (UAC cancelled or denied)");
            }
        });
    });
}

void IpcBridge::handleRelaunchElevated(int64_t reqId) {
    if (relaunchElevated(L"--relaunch")) {
        Json res = Json::object();
        res["ok"] = Json(true);
        sendResponse(reqId, true, std::move(res));
        host_.requestQuit();
    } else {
        sendResponse(reqId, false, Json::object(), "Elevation prompt cancelled or failed");
    }
}

void IpcBridge::handleGetFrecent(int64_t reqId, const Json& payload) {
    const int limit = std::clamp(static_cast<int>(payload.at("limit").asInt(8)), 1, 50);
    enqueueBgTask([this, reqId, limit]() {
        auto boosts = frecency_.snapshotBoosts();
        std::sort(boosts.begin(), boosts.end(), [](const auto& a, const auto& b) {
            return a.second > b.second;
        });

        Json items = Json::array();
        for (const auto& [pathLower, boost] : boosts) {
            if (static_cast<int>(items.size()) >= limit) {
                break;
            }
            if (pathLower.empty() || isDriveRootPath(pathLower)) {
                continue;
            }

            uint32_t id = 0;
            std::string name;
            std::string parentPath;
            std::string fullPath;
            std::string ext;
            bool isDir = false;
            bool isHidden = false;
            bool foundInIndex = false;

            {
                std::shared_lock<std::shared_mutex> lock(index_.mutex);
                if (auto hitId = index_.findByPathLower(pathLower); hitId.has_value()) {
                    const auto& entries = index_.entries();
                    if (*hitId < entries.size() && !entries[*hitId].isDeleted()) {
                        const FileEntry& e = entries[*hitId];
                        id = e.id;
                        name = std::string(index_.getName(*hitId));
                        parentPath = std::string(index_.getParentPath(*hitId));
                        fullPath = index_.getFullPath(*hitId);
                        ext = std::string(index_.getLowerExt(*hitId));
                        isDir = e.isDir();
                        isHidden = e.isHidden();
                        foundInIndex = true;
                    }
                }
            }

            const std::wstring wpath = toLongPath(utf8ToWide(foundInIndex ? fullPath : pathLower));
            const DWORD attr = GetFileAttributesW(wpath.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES) {
                continue;
            }

            if (!foundInIndex) {
                isDir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
                isHidden = (attr & FILE_ATTRIBUTE_HIDDEN) != 0;
                fullPath = pathLower;
                const size_t sep = fullPath.find_last_of("\\/");
                if (sep != std::string::npos) {
                    if (sep == 2 && fullPath[1] == ':') {
                        parentPath = fullPath.substr(0, 3);
                    } else if (sep > 0) {
                        parentPath = fullPath.substr(0, sep);
                    }
                }

                WIN32_FIND_DATAW fd{};
                HANDLE hFind = FindFirstFileW(wpath.c_str(), &fd);
                if (hFind != INVALID_HANDLE_VALUE) {
                    FindClose(hFind);
                    name = wideToUtf8(fd.cFileName);
                    if (!parentPath.empty() && !name.empty()) {
                        fullPath = (parentPath.back() == '\\')
                            ? (parentPath + name)
                            : (parentPath + "\\" + name);
                    }
                } else {
                    name = extractLeafLabel(fullPath);
                }

                if (!isDir) {
                    const size_t dot = name.rfind('.');
                    if (dot != std::string::npos && dot > 0 && dot + 1 < name.size()) {
                        ext = toLowerUtf8(name.substr(dot + 1));
                    }
                }
            }

            Json item = Json::object();
            item["id"] = Json(id);
            item["name"] = Json(name);
            item["parentPath"] = Json(parentPath);
            item["fullPath"] = Json(fullPath);
            item["ext"] = Json(ext);
            item["isDir"] = Json(isDir);
            item["isHidden"] = Json(isHidden);
            item["boost"] = Json(boost);
            items.push_back(std::move(item));
        }

        Json res = Json::object();
        res["items"] = std::move(items);
        host_.postToUiThread([this, reqId, d = std::move(res)]() mutable {
            if (!stopping_.load(std::memory_order_acquire)) {
                sendResponse(reqId, true, std::move(d));
            }
        });
    });
}

void IpcBridge::handleGetDrives(int64_t reqId) {
    enqueueBgTask([this, reqId]() {
        auto fixedDrives = detectFixedDrives();
        host_.postToUiThread([this, reqId, fixedDrives = std::move(fixedDrives)]() {
            if (stopping_.load(std::memory_order_acquire)) {
                return;
            }
            Json res = Json::object();
            res["drives"] = drivesToJson(fixedDrives);
            sendResponse(reqId, true, std::move(res));
        });
    });
}

void IpcBridge::handleWidgetControl(int64_t reqId, const Json& payload) {
    const std::string& op = payload.at("op").asString();
    host_.handleWidgetControl(op, payload);
    if (reqId > 0) {
        Json res = Json::object();
        res["ok"] = Json(true);
        res["settings"] = settings_.toJson();
        sendResponse(reqId, true, std::move(res));
    }
}

void IpcBridge::handleCopyText(int64_t reqId, const Json& payload) {
    const std::string textUtf8 = payload.at("text").asString();
    const std::wstring wide = utf8ToWide(textUtf8);
    if (!copyTextToClipboard(host_.hwnd(), wide)) {
        sendResponse(reqId, false, Json::object(), "Failed to copy text to clipboard");
        return;
    }
    Json res = Json::object();
    res["ok"] = Json(true);
    sendResponse(reqId, true, std::move(res));
}

void IpcBridge::handleStatPath(int64_t reqId, const Json& payload) {
    const std::string rawPath = payload.at("path").asString();
    enqueueBgTask([this, reqId, rawPath]() {
        std::string p = trimCopy(rawPath);
        if (p.size() >= 2 && p.front() == '"' && p.back() == '"') {
            p = trimCopy(std::string_view(p).substr(1, p.size() - 2));
        }
        for (char& ch : p) {
            if (ch == '/') {
                ch = '\\';
            }
        }

        // Collapse duplicate backslashes after index 1 (preserve leading \\ for UNC)
        std::string clean;
        clean.reserve(p.size());
        for (size_t i = 0; i < p.size(); ++i) {
            if (p[i] == '\\' && !clean.empty() && clean.back() == '\\' && i >= 2) {
                continue;
            }
            clean.push_back(p[i]);
        }
        p = std::move(clean);

        if (p.size() == 2 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':') {
            p.push_back('\\');
        }
        while (p.size() > 3 && p.back() == '\\') {
            p.pop_back();
        }

        const bool isDrivePath =
            (p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) && p[1] == ':' && p[2] == '\\');

        bool exists = false;
        bool isDir = false;
        std::string fullPath = p;
        std::string name;
        std::string parentPath;
        std::string ext;
        int64_t size = -1;
        uint64_t modified = 0;

        // Strictly allow local drive paths only (reject \\ UNC paths to avoid outbound SMB/Net-NTLMv2 leaks).
        if (isDrivePath) {
            fullPath[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(fullPath[0])));
            const std::wstring wide = utf8ToWide(fullPath);
            const std::wstring longPath = toLongPath(wide);
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (GetFileAttributesExW(longPath.c_str(), GetFileExInfoStandard, &fad)) {
                exists = true;
                isDir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                modified = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                           static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
                if (!isDir) {
                    LARGE_INTEGER li{};
                    li.HighPart = static_cast<LONG>(fad.nFileSizeHigh);
                    li.LowPart = fad.nFileSizeLow;
                    size = li.QuadPart;
                }

                if (isDrivePath && fullPath.size() == 3) {
                    name = fullPath;
                    parentPath.clear();
                } else {
                    const size_t sep = fullPath.find_last_of('\\');
                    if (sep == 2 && fullPath[1] == ':') {
                        parentPath = fullPath.substr(0, 3);
                        name = fullPath.substr(3);
                    } else if (sep != std::string::npos && sep > 1) {
                        parentPath = fullPath.substr(0, sep);
                        name = fullPath.substr(sep + 1);
                    } else {
                        name = fullPath;
                    }

                    WIN32_FIND_DATAW fd{};
                    HANDLE hFind = FindFirstFileW(longPath.c_str(), &fd);
                    if (hFind != INVALID_HANDLE_VALUE) {
                        FindClose(hFind);
                        if (fd.cFileName[0] != L'\0' &&
                            wcscmp(fd.cFileName, L".") != 0 &&
                            wcscmp(fd.cFileName, L"..") != 0) {
                            name = wideToUtf8(fd.cFileName);
                            if (!parentPath.empty() && !name.empty()) {
                                fullPath = (parentPath.back() == '\\')
                                    ? (parentPath + name)
                                    : (parentPath + "\\" + name);
                            }
                        }
                    }

                    if (!isDir) {
                        const size_t dot = name.rfind('.');
                        if (dot != std::string::npos && dot > 0 && dot + 1 < name.size()) {
                            ext = toLowerUtf8(name.substr(dot + 1));
                        }
                    }
                }
            }
        }

        Json res = Json::object();
        res["exists"] = Json(exists);
        res["isDir"] = Json(isDir);
        res["fullPath"] = Json(fullPath);
        res["name"] = Json(name);
        res["parentPath"] = Json(parentPath);
        res["ext"] = Json(ext);
        res["size"] = Json(size);
        res["modified"] = Json(modified);

        host_.postToUiThread([this, reqId, d = std::move(res)]() mutable {
            if (!stopping_.load(std::memory_order_acquire)) {
                sendResponse(reqId, true, std::move(d));
            }
        });
    });
}

void IpcBridge::handleCheckForUpdates(int64_t reqId) {
    auto alive = alive_;
    std::thread([this, alive, reqId]() {
        UpdateInfo info = checkForUpdates(kAppGithubRepo, kAppVersion);
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        host_.postToUiThread([this, alive, reqId, info = std::move(info)]() {
            if (!alive->load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire)) {
                return;
            }
            sendResponse(reqId, true, updateInfoToJson(info));
            if (info.status == "available") {
                sendEvent("updateAvailable", updateInfoToJson(info));
            }
        });
    }).detach();
}

void IpcBridge::handleInstallUpdate(int64_t reqId, const Json& payload) {
    const Json& src = payload.at("info").isObject() ? payload.at("info") : payload;

    UpdateInfo info;
    info.status = src.at("status").asString();
    info.currentVersion = src.at("currentVersion").asString();
    info.latestVersion = src.at("latestVersion").asString();
    info.releaseNotes = src.at("releaseNotes").asString();
    info.releaseUrl = src.at("releaseUrl").asString();
    info.assetName = src.at("assetName").asString();
    info.assetUrl = src.at("assetUrl").asString();
    info.sha256Url = src.at("sha256Url").asString();

    if (info.currentVersion.empty()) {
        info.currentVersion = kAppVersion;
    }
    if (info.status.empty() && !info.latestVersion.empty() && !info.assetUrl.empty()) {
        info.status = "available";
    }

    if (info.status != "available" ||
        !parseSemVer(info.latestVersion).valid ||
        !isOfficialReleaseUrl(info.assetUrl) ||
        !isOfficialReleaseUrl(info.sha256Url)) {
        sendResponse(reqId, false, Json::object(), "Invalid or unverified update package metadata");
        return;
    }

    if (updateInstalling_.exchange(true)) {
        sendResponse(reqId, false, Json::object(), "An update is already being installed");
        return;
    }

    auto alive = alive_;
    const std::wstring targetExe = getExePath();
    std::thread([this, alive, reqId, info = std::move(info), targetExe]() {
        std::string err;
        const bool ok = downloadAndStagePortableUpdate(
            info,
            targetExe,
            [this, alive](const std::string& stage, int percent, const std::string& msg) {
                if (alive->load(std::memory_order_acquire)) {
                    emitUpdateProgress(stage, percent, msg);
                }
            },
            err);

        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        host_.postToUiThread([this, alive, reqId, ok, err = std::move(err)]() {
            updateInstalling_.store(false, std::memory_order_release);
            if (!alive->load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire)) {
                return;
            }
            if (!ok) {
                emitUpdateProgress("error", 0, err.empty() ? "Update failed" : err);
                sendResponse(reqId, false, Json::object(), err.empty() ? "Update failed" : err);
                return;
            }
            Json res = Json::object();
            res["ok"] = Json(true);
            sendResponse(reqId, true, std::move(res));
            host_.requestQuit();
        });
    }).detach();
}

void IpcBridge::handleOpenExternalUrl(int64_t reqId, const Json& payload) {
    const std::string urlUtf8 = trimCopy(payload.at("url").asString());
    if (urlUtf8.empty()) {
        sendResponse(reqId, false, Json::object(), "URL cannot be empty");
        return;
    }
    const std::wstring urlWide = utf8ToWide(urlUtf8);
    enqueueBgTask([this, reqId, urlWide]() {
        const bool ok = openExternalUrl(urlWide);
        host_.postToUiThread([this, reqId, ok]() {
            if (stopping_.load(std::memory_order_acquire)) {
                return;
            }
            if (!ok) {
                sendResponse(reqId, false, Json::object(), "Invalid or blocked URL (only HTTPS links are allowed)");
                return;
            }
            Json res = Json::object();
            res["ok"] = Json(true);
            sendResponse(reqId, true, std::move(res));
        });
    });
}

void IpcBridge::scheduleStartupUpdateCheck() {
    if (host_.isWidgetHost() || startupUpdateScheduled_) {
        return;
    }
    startupUpdateScheduled_ = true;

    const std::string_view repo(kAppGithubRepo);
    if (!settings_.checkUpdatesOnStartup ||
        repo.empty() ||
        repo.find("YOUR_GITHUB_USERNAME") != std::string_view::npos) {
        return;
    }

    auto alive = alive_;
    std::thread([this, alive]() {
        for (int i = 0; i < 25; ++i) {
            if (!alive->load(std::memory_order_acquire)) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
        if (!alive->load(std::memory_order_acquire)) {
            return;
        }
        UpdateInfo info = checkForUpdates(kAppGithubRepo, kAppVersion);
        if (!alive->load(std::memory_order_acquire) || info.status != "available") {
            return;
        }
        host_.postToUiThread([this, alive, info = std::move(info)]() {
            if (!alive->load(std::memory_order_acquire) || stopping_.load(std::memory_order_acquire)) {
                return;
            }
            if (!settings_.checkUpdatesOnStartup) {
                return;
            }
            if (!settings_.dismissedUpdateVersion.empty() &&
                settings_.dismissedUpdateVersion == info.latestVersion) {
                return;
            }
            sendEvent("updateAvailable", updateInfoToJson(info));
        });
    }).detach();
}

}  // namespace searcher
